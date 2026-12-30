/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
 *
 * Strawberry is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Strawberry is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "config.h"

#include <algorithm>
#include <utility>
#include <memory>

#include <QObject>
#include <QCoreApplication>
#include <QPointer>
#include <QThreadPool>
#include <QHash>
#include <QThread>
#include <QFuture>
#include <QPromise>
#include <QMutex>
#include <QIODevice>
#include <QDir>
#include <QFile>
#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUuid>
#include <QSqlDatabase>
#include <QSqlError>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/logging.h"
#include "core/scopedtransaction.h"
#include "core/song.h"
#include "core/sqlquery.h"
#include "core/sqlrow.h"
#include "collection/collectionbackend.h"
#include "tagger/taggerclient.h"
#include "playlistitem.h"
#include "playlistitemsavedata.h"
#include "playlistbackend.h"
#include "playlistparsers/cueparser.h"
#include "smartplaylists/playlistgenerator.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {
constexpr int kSongTableJoins = 2;

SongList PlaylistSongs(const PlaylistItemPtrList &items, const bool for_export) {

  SongList songs;
  songs.reserve(items.count());
  for (const PlaylistItemPtr &item : items) {
    const Song song = item->EffectiveMetadata();
    // Keep placeholders when reading saved rows, but omit deleted tracks from an exported file.
    if (for_export && item->source() == Song::Source::Collection && song.url().isEmpty()) continue;
    songs << song;
  }
  return songs;

}

void ReadCueSheets(const CueParser &parser, PlaylistItemPtrList &items, const std::function<bool()> &cancelled) {

  // Each restore owns its cache. Cache failed opens too, since one unavailable
  // share can otherwise cause a separate timeout for every track on a disc.
  QHash<QString, SongList> sheets;
  for (const PlaylistItemPtr &item : std::as_const(items)) {
    if (cancelled && cancelled()) return;
    if (item->source() != Song::Source::LocalFile) continue;
    const Song song = item->EffectiveMetadata();
    if (!song.has_cue()) continue;

    const QString cue_path = song.cue_path();
    auto it = sheets.constFind(cue_path);
    if (it == sheets.cend()) {
      QFile file(cue_path);
      SongList tracks;
      if (file.open(QIODevice::ReadOnly)) {
        if (cancelled && cancelled()) return;
        // A playlist file remains a file even if the album is now indexed.
        tracks = parser.Load(&file, cue_path, QDir(cue_path.section(u'/', 0, -2)), false, cancelled).songs;
      }
      it = sheets.insert(cue_path, tracks);
    }
    for (const Song &from_list : it.value()) {
      if (from_list.url().toEncoded() != song.url().toEncoded() || from_list.beginning_nanosec() != song.beginning_nanosec()) continue;
      // Preserve the playlist UUID and each section's own statistics, rating
      // and artwork, including a cleared rating or a play count of zero.
      const Song saved_song = item->OriginalMetadata();
      Song cue_song = from_list;
      cue_song.MergeUserSetData(saved_song, false, false);
      cue_song.set_playcount(saved_song.playcount());
      cue_song.set_rating(saved_song.rating());
      item->SetOriginalMetadata(cue_song);
      break;
    }
  }

}

}  // namespace

PlaylistBackend::PlaylistBackend(const SharedPtr<Database> database,
                                 const SharedPtr<TaggerClient> tagger_client,
                                 const SharedPtr<CollectionBackend> collection_backend,
                                 QObject *parent)
    : QObject(parent),
      database_(database),
      tagger_client_(tagger_client),
      collection_backend_(collection_backend),
      original_thread_(nullptr) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  original_thread_ = thread();

}

void PlaylistBackend::Close() {

  if (database_) {
    QMutexLocker l(database_->Mutex());
    database_->Close();
  }

}

void PlaylistBackend::ExitAsync() {
  QMetaObject::invokeMethod(this, &PlaylistBackend::Exit, Qt::QueuedConnection);
}

void PlaylistBackend::Exit() {

  Q_ASSERT(QThread::currentThread() == thread());

  moveToThread(original_thread_);
  Q_EMIT ExitFinished();

}

PlaylistBackend::PlaylistList PlaylistBackend::GetAllPlaylists() {
  return GetPlaylists(GetPlaylistsFlags::GetPlaylists_All);
}

PlaylistBackend::PlaylistList PlaylistBackend::GetAllOpenPlaylists() {
  return GetPlaylists(GetPlaylistsFlags::GetPlaylists_OpenInUi);
}

PlaylistBackend::PlaylistList PlaylistBackend::GetAllFavoritePlaylists() {
  return GetPlaylists(GetPlaylistsFlags::GetPlaylists_Favorite);
}

PlaylistBackend::PlaylistList PlaylistBackend::GetPlaylists(const GetPlaylistsFlags flags) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  PlaylistList ret;

  QStringList condition_list;
  if (flags & GetPlaylistsFlags::GetPlaylists_OpenInUi) {
    condition_list << u"ui_order != -1"_s;
  }
  if (flags & GetPlaylistsFlags::GetPlaylists_Favorite) {
    condition_list << u"is_favorite != 0"_s;
  }
  QString condition;
  if (!condition_list.isEmpty()) {
    condition = " WHERE "_L1 + condition_list.join(" OR "_L1);
  }

  SqlQuery q(db);
  q.prepare(u"SELECT ROWID, name, last_played, special_type, ui_path, is_favorite, dynamic_playlist_type, dynamic_playlist_data, dynamic_playlist_backend FROM playlists "_s + condition + u" ORDER BY ui_order"_s);
  if (!q.Exec()) {
    database_->ReportErrors(q);
    return ret;
  }

  while (q.next()) {
    Playlist p;
    p.id = q.value(0).toInt();
    p.name = q.value(1).toString();
    p.last_played = q.value(2).toInt();
    p.special_type = q.value(3).toString();
    p.ui_path = q.value(4).toString();
    p.favorite = q.value(5).toBool();
    p.dynamic_type = static_cast<PlaylistGenerator::Type>(q.value(6).toInt());
    p.dynamic_data = q.value(7).toByteArray();
    p.dynamic_backend = q.value(8).toString();
    ret << p;
  }

  if (q.lastError().isValid()) {
    database_->ReportErrors(q);
  }

  return ret;

}

PlaylistBackend::Playlist PlaylistBackend::GetPlaylist(const int id, bool *success) {

  if (success) *success = false;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  SqlQuery q(db);
  q.prepare(u"SELECT ROWID, name, last_played, special_type, ui_path, is_favorite, dynamic_playlist_type, dynamic_playlist_data, dynamic_playlist_backend FROM playlists WHERE ROWID=:id"_s);

  q.BindValue(u":id"_s, id);
  if (!q.Exec()) {
    database_->ReportErrors(q);
    return Playlist();
  }

  const bool found = q.next();
  if (q.lastError().isValid()) {
    database_->ReportErrors(q);
    return Playlist();
  }

  if (success) *success = true;

  if (!found) return Playlist();

  Playlist p;
  p.id = q.value(0).toInt();
  p.name = q.value(1).toString();
  p.last_played = q.value(2).toInt();
  p.special_type = q.value(3).toString();
  p.ui_path = q.value(4).toString();
  p.favorite = q.value(5).toBool();
  p.dynamic_type = static_cast<PlaylistGenerator::Type>(q.value(6).toInt());
  p.dynamic_data = q.value(7).toByteArray();
  p.dynamic_backend = q.value(8).toString();

  return p;

}

QString PlaylistBackend::PlaylistItemsQuery() {

  return QStringLiteral("SELECT %1, %2, p.type, p.uuid FROM playlist_items AS p "
                        "LEFT JOIN songs ON p.type = songs.source AND p.collection_id = songs.ROWID "
                        "WHERE p.playlist = :playlist ORDER BY p.ROWID"
                        ).arg(Song::JoinSpec(u"songs"_s),
                              Song::JoinSpec(u"p"_s));

}

PlaylistItemPtrList PlaylistBackend::GetPlaylistItems(const int playlist_id, bool *success) {

  PlaylistItemPtrList items = ReadPlaylistItems(playlist_id, success);
  if (HasCueData(items)) RestoreCueData(items);
  return items;

}

PlaylistItemPtrList PlaylistBackend::ReadPlaylistItems(const int playlist_id, bool *success) {

  PlaylistItemPtrList playlist_items;

  {

    QMutexLocker l(database_->Mutex());
    QSqlDatabase db(database_->Connect());
    SqlQuery q(db);
    // Forward iterations only may be faster
    q.setForwardOnly(true);
    q.prepare(PlaylistItemsQuery());
    q.BindValue(u":playlist"_s, playlist_id);
    // Don't return early on errors, the connection must be closed below.
    const bool executed = q.Exec();
    if (executed) {
      while (q.next()) {
        playlist_items << NewPlaylistItemFromQuery(SqlRow(q));
      }
    }
    // next() also returns false on a read error. A partial list must not replace the saved playlist.
    const bool failed = !executed || q.lastError().isValid();
    if (failed) {
      database_->ReportErrors(q);
      playlist_items.clear();
    }
    if (success) *success = !failed;

  }

  if (QThread::currentThread() != thread() && QThread::currentThread() != original_thread_) {
    Close();
  }

  return playlist_items;

}

SongList PlaylistBackend::SongsForExport(const PlaylistItemPtrList &items) {

  return PlaylistSongs(items, true);

}

QFuture<SongList> PlaylistBackend::GetPlaylistSongsAsync(const int playlist_id) {

  // Queue the read between earlier saves and any subsequent removal. If this
  // backend is destroyed first, destruction of the queued promise cancels the future.
  QThreadPool *pool = FileThreadPool();
  const auto promise = make_shared<QPromise<SongList>>();
  promise->start();
  const QFuture<SongList> future = promise->future();
  QMetaObject::invokeMethod(this, [this, promise, playlist_id, pool]() {
    if (promise->isCanceled()) {
      promise->finish();
      return;
    }
    bool success = false;
    PlaylistItemPtrList items = ReadPlaylistItems(playlist_id, &success);
    if (success && items.isEmpty()) {
      // A stale file dialog can outlive its playlist. Only an existing,
      // intentionally empty playlist may replace the destination with no rows.
      const Playlist playlist = GetPlaylist(playlist_id, &success);
      if (success && playlist.id != playlist_id) {
        database_->ReportError(tr("The playlist was removed before it could be exported."));
        success = false;
      }
    }
    if (success && !promise->isCanceled() && HasCueData(items)) {
      // Hand off only the snapshot and the tag reader. The database thread
      // remains available for later saves and the backend can be destroyed.
      pool->start([promise, tagger = tagger_client_, items = std::move(items)]() mutable {
        if (!promise->isCanceled()) {
          CueParser parser(tagger, nullptr);
          ReadCueSheets(parser, items, [&promise]() { return promise->isCanceled(); });
          if (!promise->isCanceled()) promise->addResult(SongsForExport(items));
        }
        promise->finish();
      });
      return;
    }
    if (success) promise->addResult(SongsForExport(items));
    promise->finish();
  }, Qt::QueuedConnection);

  return future;

}

SongList PlaylistBackend::GetPlaylistSongs(const int playlist_id, bool *success) {

  return PlaylistSongs(GetPlaylistItems(playlist_id, success), false);

}

PlaylistItemPtr PlaylistBackend::NewPlaylistItemFromQuery(const SqlRow &row) {

  // The song tables get joined first
  const int playlist_row = static_cast<int>(Song::kRowIdColumns.count()) * kSongTableJoins;
  const Song::Source source = static_cast<Song::Source>(row.value(playlist_row).toInt());
  const QUuid uuid = QUuid::fromString(row.value(playlist_row + 1).toString());
  PlaylistItemPtr item = PlaylistItem::NewFromSource(source, uuid);
  item->InitFromQuery(row);

  return item;

}

bool PlaylistBackend::HasCueData(const PlaylistItemPtrList &items) {

  return std::any_of(items.cbegin(), items.cend(), [](const PlaylistItemPtr &item) {
    return item->source() == Song::Source::LocalFile && item->EffectiveMetadata().has_cue();
  });

}

QThreadPool *PlaylistBackend::FileThreadPool() {

  // Keep slow CUE reads off the database and global workers. File existence
  // checks have their own serial queue, so they cannot block required exports.
  static QPointer<QThreadPool> pool;
  if (!pool) {
    pool = new QThreadPool(QCoreApplication::instance());
    pool->setObjectName(u"PlaylistFiles"_s);
    pool->setMaxThreadCount(4);
    // The tag reader still needs Qt. Join before Qt clears the application
    // instance, instead of waiting in the thread pool's destructor afterwards.
    qAddPostRoutine([]() { if (pool) pool->waitForDone(); });
  }
  return pool;

}

void PlaylistBackend::RestoreCueData(PlaylistItemPtrList &items, const std::function<bool()> &cancelled) const {

  CueParser parser(tagger_client_, collection_backend_);
  ReadCueSheets(parser, items, cancelled);

}

bool PlaylistBackend::CheckTransactionStarted(const ScopedTransaction &transaction) {

  if (transaction.started()) return true;

  database_->ReportError(tr("Could not save the playlist changes to the database, the transaction could not be started: %1").arg(transaction.error()));

  return false;

}

void PlaylistBackend::CommitTransaction(ScopedTransaction &transaction) {

  // The changes are rolled back when the commit fails, like when the disk is full.
  if (!transaction.Commit()) {
    database_->ReportError(tr("Could not save the playlist changes to the database: %1").arg(transaction.error()));
  }

}

void PlaylistBackend::SavePlaylistAsync(const int playlist_id, const PlaylistItemSaveDataList &items, const int last_played, PlaylistGeneratorPtr dynamic) {

  QMetaObject::invokeMethod(this, "SavePlaylist", Qt::QueuedConnection, Q_ARG(int, playlist_id), Q_ARG(PlaylistItemSaveDataList, items), Q_ARG(int, last_played), Q_ARG(PlaylistGeneratorPtr, dynamic));

}

void PlaylistBackend::SavePlaylist(const int playlist_id, const PlaylistItemSaveDataList &items, const int last_played, PlaylistGeneratorPtr dynamic) {

  if (playlist_id < 0) return;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  qLog(Debug) << "Saving playlist" << playlist_id;

  ScopedTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  // The save is queued, the items of a playlist which was removed before it runs are not saved again.
  {
    SqlQuery q(db);
    q.prepare(u"SELECT ROWID FROM playlists WHERE ROWID = :playlist"_s);
    q.BindValue(u":playlist"_s, playlist_id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
    if (!q.next()) {
      if (q.lastError().isValid()) database_->ReportErrors(q);
      else qLog(Debug) << "Not saving removed playlist" << playlist_id;
      return;
    }
  }

  // Clear the existing items in the playlist
  {
    SqlQuery q(db);
    q.prepare(u"DELETE FROM playlist_items WHERE playlist = :playlist"_s);
    q.BindValue(u":playlist"_s, playlist_id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  // Save the new ones
  for (const PlaylistItemSaveData &item : items) {
    SqlQuery q(db);
    q.prepare(u"INSERT INTO playlist_items (playlist, type, uuid, collection_id, "_s + Song::kColumnSpec + u") VALUES (:playlist, :type, :uuid, :collection_id, "_s + Song::kBindSpec + u")"_s);
    q.BindValue(u":playlist"_s, playlist_id);
    q.BindValue(u":type"_s, static_cast<int>(item.source));
    q.BindValue(u":uuid"_s, item.uuid.toString(QUuid::WithoutBraces));
    q.BindValue(u":collection_id"_s, item.collection_id);
    item.song.BindToQuery(&q);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  // Update the last played track number
  {
    SqlQuery q(db);
    q.prepare(u"UPDATE playlists SET last_played=:last_played, dynamic_playlist_type=:dynamic_type, dynamic_playlist_data=:dynamic_data, dynamic_playlist_backend=:dynamic_backend WHERE ROWID=:playlist"_s);
    q.BindValue(u":last_played"_s, last_played);
    if (dynamic) {
      q.BindValue(u":dynamic_type"_s, static_cast<int>(dynamic->type()));
      q.BindValue(u":dynamic_data"_s, dynamic->Save());
      q.BindValue(u":dynamic_backend"_s, dynamic->collection()->songs_table());
    }
    else {
      q.BindValue(u":dynamic_type"_s, 0);
      q.BindValue(u":dynamic_data"_s, QByteArray());
      q.BindValue(u":dynamic_backend"_s, QString());
    }
    q.BindValue(u":playlist"_s, playlist_id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  CommitTransaction(transaction);

}

void PlaylistBackend::SavePlaylistItemsAsync(const int playlist_id, const PlaylistItemSaveDataList &items) {

  QMetaObject::invokeMethod(this, "SavePlaylistItems", Qt::QueuedConnection, Q_ARG(int, playlist_id), Q_ARG(PlaylistItemSaveDataList, items));

}

void PlaylistBackend::SavePlaylistItems(const int playlist_id, const PlaylistItemSaveDataList &items) {

  if (playlist_id < 0) return;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  qLog(Debug) << "Saving" << items.count() << "items in playlist" << playlist_id;

  ScopedTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  // The row order of a playlist is its ROWID order, which an update leaves alone, unlike the delete and re-insert SavePlaylist() does.
  for (const PlaylistItemSaveData &item : items) {
    SqlQuery q(db);
    q.prepare(u"UPDATE playlist_items SET type=:type, collection_id=:collection_id, "_s + Song::kUpdateSpec + u" WHERE playlist=:playlist AND uuid=:uuid"_s);
    q.BindValue(u":playlist"_s, playlist_id);
    q.BindValue(u":type"_s, static_cast<int>(item.source));
    q.BindValue(u":uuid"_s, item.uuid.toString(QUuid::WithoutBraces));
    q.BindValue(u":collection_id"_s, item.collection_id);
    item.song.BindToQuery(&q);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  CommitTransaction(transaction);

}

void PlaylistBackend::SavePlaylistLastPlayedAsync(const int playlist_id, const int last_played) {

  QMetaObject::invokeMethod(this, "SavePlaylistLastPlayed", Qt::QueuedConnection, Q_ARG(int, playlist_id), Q_ARG(int, last_played));

}

void PlaylistBackend::SavePlaylistLastPlayed(const int playlist_id, const int last_played) {

  if (playlist_id < 0) return;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  qLog(Debug) << "Saving last played" << last_played << "in playlist" << playlist_id;

  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET last_played=:last_played WHERE ROWID=:playlist"_s);
  q.BindValue(u":last_played"_s, last_played);
  q.BindValue(u":playlist"_s, playlist_id);

  if (!q.Exec()) {
    database_->ReportErrors(q);
  }

}

int PlaylistBackend::CreatePlaylist(const QString &name, const QString &special_type) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  SqlQuery q(db);
  q.prepare(u"INSERT INTO playlists (name, special_type) VALUES (:name, :special_type)"_s);
  q.BindValue(u":name"_s, name);
  q.BindValue(u":special_type"_s, special_type);
  if (!q.Exec()) {
    database_->ReportErrors(q);
    return -1;
  }

  return q.lastInsertId().toInt();

}

void PlaylistBackend::RemovePlaylistAsync(const int id) {

  QMetaObject::invokeMethod(this, [this, id]() { RemovePlaylist(id); }, Qt::QueuedConnection);

}

void PlaylistBackend::NotifyPlaylistSavedAsync(const int id, const quint64 sequence) {

  QMetaObject::invokeMethod(this, [this, id, sequence]() { Q_EMIT PlaylistSaved(id, sequence); }, Qt::QueuedConnection);

}

void PlaylistBackend::RemovePlaylist(int id) {

  if (id < 0) return;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());

  ScopedTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  {
    SqlQuery q(db);
    q.prepare(u"DELETE FROM playlists WHERE ROWID=:id"_s);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  {
    SqlQuery q(db);
    q.prepare(u"DELETE FROM playlist_items WHERE playlist=:id"_s);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  CommitTransaction(transaction);

}

void PlaylistBackend::RenamePlaylist(const int id, const QString &new_name) {

  if (id < 0) return;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());
  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET name=:name WHERE ROWID=:id"_s);
  q.BindValue(u":name"_s, new_name);
  q.BindValue(u":id"_s, id);

  if (!q.Exec()) {
    database_->ReportErrors(q);
  }

}

bool PlaylistBackend::FavoritePlaylist(const int id, const bool is_favorite) {

  if (id < 0) return false;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());
  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET is_favorite=:is_favorite WHERE ROWID=:id"_s);
  q.BindValue(u":is_favorite"_s, is_favorite ? 1 : 0);
  q.BindValue(u":id"_s, id);

  if (!q.Exec()) {
    database_->ReportErrors(q);
    return false;
  }
  if (q.numRowsAffected() != 1) {
    database_->ReportError(tr("Could not update the playlist's favorite status."));
    return false;
  }

  return true;

}

void PlaylistBackend::SetPlaylistOrder(const QList<int> &ids, const QList<int> &closed_ids) {

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());
  ScopedTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  SqlQuery q(db);
  // A closed non-favorite is deleted asynchronously. If deletion fails, it
  // must still open on startup, since it cannot be reopened from Favorites.
  q.prepare(u"UPDATE playlists SET ui_order=-1 WHERE ROWID=:id AND is_favorite != 0"_s);
  for (const int id : closed_ids) {
    if (id < 0) continue;
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  q.prepare(u"UPDATE playlists SET ui_order=:index WHERE ROWID=:id"_s);
  int position = 0;
  for (const int id : ids) {
    // Album Mode previews have negative IDs and must not occupy saved tab positions.
    if (id < 0) continue;
    q.BindValue(u":index"_s, position++);
    q.BindValue(u":id"_s, id);
    if (!q.Exec()) {
      database_->ReportErrors(q);
      return;
    }
  }

  CommitTransaction(transaction);

}

void PlaylistBackend::SetPlaylistUiPath(const int id, const QString &path) {

  if (id < 0) return;

  QMutexLocker l(database_->Mutex());
  QSqlDatabase db(database_->Connect());
  SqlQuery q(db);
  q.prepare(u"UPDATE playlists SET ui_path=:path WHERE ROWID=:id"_s);

  ScopedTransaction transaction(&db);
  if (!CheckTransactionStarted(transaction)) return;

  q.BindValue(u":path"_s, path);
  q.BindValue(u":id"_s, id);
  if (!q.Exec()) {
    database_->ReportErrors(q);
    return;
  }

  CommitTransaction(transaction);

}
