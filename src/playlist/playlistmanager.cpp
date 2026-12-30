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

#include <utility>

#include <QtGlobal>
#include <QObject>
#include <QDialog>
#include <QFutureWatcher>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QScopeGuard>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QUrl>
#include <QUndoStack>
#include <QAbstractItemModel>
#include <QScrollBar>
#include <QSettings>
#include <QMessageBox>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/settings.h"
#include "constants/filenameconstants.h"
#include "utilities/fileutils.h"
#include "utilities/timeutils.h"
#include "collection/collectionbackend.h"
#include "covermanager/currentalbumcoverloader.h"
#include "constants/playlistsettings.h"
#include "playlist.h"
#include "playlistbackend.h"
#include "playlistcontainer.h"
#include "playlistmanager.h"
#include "playlistitem.h"
#include "playlistview.h"
#include "playlistsaveoptionsdialog.h"
#include "playlistparsers/playlistparser.h"
#include "dialogs/saveplaylistsdialog.h"

using namespace Qt::Literals::StringLiterals;

class ParserBase;

PlaylistManager::PlaylistManager(const SharedPtr<TaskManager> task_manager,
                                 const SharedPtr<TaggerClient> tagger_client,
                                 const SharedPtr<UrlHandlers> url_handlers,
                                 const SharedPtr<PlaylistBackend> playlist_backend,
                                 const SharedPtr<CollectionBackend> collection_backend,
                                 const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
                                 QObject *parent)
    : PlaylistManagerInterface(parent),
      task_manager_(task_manager),
      tagger_client_(tagger_client),
      url_handlers_(url_handlers),
      playlist_backend_(playlist_backend),
      collection_backend_(collection_backend),
      current_albumcover_loader_(current_albumcover_loader),
      sequence_(nullptr),
      parser_(nullptr),
      playlist_container_(nullptr),
      current_(-1),
      active_(-1),
      last_playlist_(-1),
      album_preview_(-1),
      next_temporary_id_(-2),
      save_sequence_(0) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  QObject::connect(&*playlist_backend_, &PlaylistBackend::PlaylistSaved, this, &PlaylistManager::ClosedPlaylistSaved);

}

PlaylistManager::~PlaylistManager() {

  // A destroyed playlist must not start another pass over partially deleted tabs.
  saving_pending_playlists_ = false;
  const QList<Data> datas = playlists_.values();
  for (const Data &data : datas) delete data.p;

}

void PlaylistManager::Init(PlaylistSequence *sequence, PlaylistContainer *playlist_container) {

  sequence_ = sequence;
  playlist_container_ = playlist_container;

  parser_ = new PlaylistParser(tagger_client_, collection_backend_, this);

  QObject::connect(&*collection_backend_, &CollectionBackend::SongsMoved, this, &PlaylistManager::ApplyCollectionChanges);
  QObject::connect(&*collection_backend_, &CollectionBackend::SongsChanged, this, &PlaylistManager::UpdateCollectionSongs);
  QObject::connect(&*collection_backend_, &CollectionBackend::SongsStatisticsChanged, this, &PlaylistManager::UpdateCollectionSongs);
  QObject::connect(&*collection_backend_, &CollectionBackend::SongsRatingChanged, this, &PlaylistManager::UpdateCollectionSongs);
  QObject::connect(&*collection_backend_, &CollectionBackend::SongsLyricsChanged, this, &PlaylistManager::UpdateCollectionSongs);

  QObject::connect(parser_, &PlaylistParser::Error, this, &PlaylistManager::Error);

  const PlaylistBackend::PlaylistList playlists = playlist_backend_->GetAllOpenPlaylists();
  for (const PlaylistBackend::Playlist &p : playlists) {
    AddPlaylist(p.id, p.name, p.special_type, p.ui_path, p.favorite);
  }

  if (playlists_.isEmpty() && !New(tr("Playlist"))) {
    // Playback and the view need a current playlist even when the database is
    // unavailable. Allow file export without claiming this tab will persist.
    const int id = next_temporary_id_--;
    Playlist *temporary = new Playlist(task_manager_, url_handlers_, nullptr, collection_backend_, tagger_client_, id, QString(), false);
    temporary->set_sequence(sequence_);
    RegisterPlaylist(temporary, id, tr("Temporary playlist (unsaved)"), false);
  }

  // A restore can be cancelled and a playlist can be deleted while it's restoring, both have to count as loaded, since playback and the command-line options wait for all the playlists.
  for (const Data &data : std::as_const(playlists_)) {
    Playlist *playlist = data.p;
    if (!playlist->is_restoring()) continue;
    playlists_loading_ << playlist;
    QObject::connect(playlist, &Playlist::RestoreDone, this, [this, playlist]() { PlaylistLoadingFinished(playlist); }, Qt::SingleShotConnection);
  }

  Q_EMIT PlaylistManagerInitialized();

  if (playlists_loading_.isEmpty()) {
    Q_EMIT AllPlaylistsLoaded();
  }

}

void PlaylistManager::PlaylistLoadingFinished(Playlist *playlist) {

  if (!playlists_loading_.remove(playlist)) return;

  if (playlists_loading_.isEmpty()) {
    Q_EMIT AllPlaylistsLoaded();
  }

}

void PlaylistManager::SavePendingPlaylistsAsync() {

  if (saving_pending_playlists_) return;
  saving_pending_playlists_ = true;

  // Retry a failed read once at shutdown, never on every pass over the playlists.
  for (const Data &data : std::as_const(playlists_)) {
    data.p->CancelRescansForExit();
    if (!data.album) data.p->RetryFailedRestore();
  }
  for (const ClosedPlaylist &closed : std::as_const(closed_playlists_)) {
    closed.playlist->CancelRescansForExit();
    closed.playlist->RetryFailedRestore();
  }
  CheckPendingPlaylistsSaved();

}

void PlaylistManager::CheckPendingPlaylistsSaved() {

  if (!saving_pending_playlists_ || !playlists_saving_.isEmpty()) return;

  // A tab can be opened or edited while an export, restore or insert is
  // pending. Flush its timer before the backend's exit request is queued.
  for (const Data &data : std::as_const(playlists_)) {
    if (!data.album) SaveBeforeExit(data.p);
  }
  for (const ClosedPlaylist &closed : std::as_const(closed_playlists_)) {
    SaveBeforeExit(closed.playlist);
  }
  if (!playlists_saving_.isEmpty() || pending_file_saves_ != 0) return;

  saving_pending_playlists_ = false;
  Q_EMIT PendingPlaylistsSaved();

}

void PlaylistManager::SaveBeforeExit(Playlist *playlist) {

  // A pending edit can trigger a retry after an earlier read failure.
  if (!playlist->is_restoring()) playlist->SavePending();
  if (!playlist->is_restoring() && !playlist->has_pending_inserts()) return;

  playlists_saving_.insert(playlist);
  const auto finished = playlist->is_restoring() ? &Playlist::RestoreDone : &Playlist::PendingInsertsFinished;
  const auto destroyed_connection = QObject::connect(playlist, &QObject::destroyed, this, [this, playlist]() { PendingPlaylistSaved(playlist); }, Qt::SingleShotConnection);
  QObject::connect(playlist, finished, this, [this, playlist, destroyed_connection]() {
    QObject::disconnect(destroyed_connection);
    PendingPlaylistSaved(playlist);
  }, Qt::SingleShotConnection);

}

void PlaylistManager::PendingPlaylistSaved(Playlist *playlist) {

  if (playlists_saving_.remove(playlist)) CheckPendingPlaylistsSaved();

}

QList<int> PlaylistManager::playlist_ids() const {

  QList<int> ids;
  for (auto it = playlists_.cbegin(); it != playlists_.cend(); ++it) {
    if (!it->album) ids << it.key();
  }
  return ids;

}

bool PlaylistManager::IsAlbumPlaylist(const int id) const {
  const auto it = playlists_.constFind(id);
  return it != playlists_.cend() && it->album;
}

Playlist *PlaylistManager::ShowAlbum(const SongList &songs, const QString &title) {

  // Reuse an unchanged snapshot, especially when it is playing, so its current row, queue and item identities are retained.
  for (auto it = playlists_.begin(); it != playlists_.end(); ++it) {
    if (!it->album) continue;
    const SongList existing = it->p->GetAllSongs();
    if (existing.count() != songs.count()) continue;
    bool matches = true;
    for (int i = 0; i < songs.count(); ++i) {
      if (existing[i] != songs[i] || existing[i].id() != songs[i].id()) {
        matches = false;
        break;
      }
    }
    if (!matches) continue;
    const bool changed = current_ != it.key() || it->name != title;
    it->name = title;
    album_preview_ = it.key();
    Playlist *preview = it->p;
    if (changed) SetCurrentPlaylist(album_preview_);
    RemoveUnusedAlbumPlaylists();
    return preview;
  }

  // Never refill a playing album while browsing: it remains the playback snapshot until another track is explicitly played.
  const int id = next_temporary_id_--;
  Playlist *preview = new Playlist(task_manager_, url_handlers_, nullptr, collection_backend_, tagger_client_, id, QString(), false);
  preview->set_sequence(sequence_);
  preview->InsertSongsOrCollectionItems(songs);
  preview->undo_stack()->clear();
  RegisterPlaylist(preview, id, title, false, true);
  album_preview_ = id;
  SetCurrentPlaylist(id);
  RemoveUnusedAlbumPlaylists();
  return preview;

}

void PlaylistManager::ShowPlaylists() {

  if (playlists_.contains(last_playlist_) && !IsAlbumPlaylist(last_playlist_)) {
    SetCurrentPlaylist(last_playlist_);
  }

}

void PlaylistManager::RemoveUnusedAlbumPlaylists() {

  for (auto it = playlists_.begin(); it != playlists_.end();) {
    if (!it->album || it.key() == active_ || it.key() == album_preview_) {
      ++it;
      continue;
    }
    Playlist *playlist = it->p;
    it = playlists_.erase(it);
    UnregisterPlaylist(playlist);
    delete playlist;
  }

}

QList<Playlist*> PlaylistManager::GetAllPlaylists() const {

  QList<Playlist*> result;

  const QList<Data> datas = playlists_.values();
  result.reserve(datas.count());
  for (const Data &data : datas) {
    result.append(data.p);
  }

  return result;

}

QItemSelection PlaylistManager::selection(const int id) const {
  QMap<int, Data>::const_iterator it = playlists_.find(id);
  if (it == playlists_.constEnd()) return QItemSelection();
  return it->selection;
}

Playlist *PlaylistManager::AddPlaylist(const int id, const QString &name, const QString &special_type, const QString &ui_path, const bool favorite) {

  Playlist *ret = new Playlist(task_manager_, url_handlers_, playlist_backend_, collection_backend_, tagger_client_, id, special_type, favorite);
  ret->set_sequence(sequence_);
  ret->set_ui_path(ui_path);

  RegisterPlaylist(ret, id, name, favorite);

  return ret;

}

void PlaylistManager::RegisterPlaylist(Playlist *playlist, const int id, const QString &name, const bool favorite, const bool album) {

  // A tab can be opened or a closed favorite reused while waiting for saves.
  if (saving_pending_playlists_) playlist->CancelRescansForExit();

  QObject::connect(playlist, &Playlist::CurrentSongChanged, this, &PlaylistManager::CurrentSongChanged);
  QObject::connect(playlist, &Playlist::CurrentSongMetadataChanged, this, &PlaylistManager::CurrentSongMetadataChanged);
  QObject::connect(playlist, &Playlist::PlaylistChanged, this, &PlaylistManager::OneOfPlaylistsChanged);
  QObject::connect(playlist, &Playlist::QueueChanged, this, &PlaylistManager::OneOfPlaylistsQueueChanged);
  QObject::connect(playlist, &Playlist::PlaylistChanged, this, &PlaylistManager::UpdateSummaryText);
  QObject::connect(playlist, &Playlist::EditingFinished, this, &PlaylistManager::EditingFinished);
  QObject::connect(playlist, &Playlist::Error, this, &PlaylistManager::Error);
  QObject::connect(playlist, &Playlist::StatusMessage, this, &PlaylistManager::StatusMessage);
  QObject::connect(playlist, &Playlist::PlayRequested, this, &PlaylistManager::PlayRequested);
  QObject::connect(playlist, &Playlist::Rename, this, &PlaylistManager::Rename);
  QObject::connect(playlist, &Playlist::PlaylistItemsAdded, this, &PlaylistManager::PlaylistItemsAdded);
  QObject::connect(playlist, &Playlist::PlaylistItemsRemoved, this, &PlaylistManager::PlaylistItemsRemoved);
  QObject::connect(playlist, &Playlist::PlaylistItemMetadataChanged, this, &PlaylistManager::PlaylistItemMetadataChanged);
  QObject::connect(playlist_container_->view(), &PlaylistView::ColumnAlignmentChanged, playlist, &Playlist::SetColumnAlignment);
  QObject::connect(&*current_albumcover_loader_, &CurrentAlbumCoverLoader::AlbumCoverLoaded, playlist, &Playlist::AlbumCoverLoaded);

  playlists_[id] = Data(playlist, name, album);

  if (!album) {
    if (id >= 0) opened_playlist_ids_.insert(id);
    Q_EMIT PlaylistAdded(id, name, favorite);
  }

  if (current_ == -1) {
    SetCurrentPlaylist(id);
  }
  if (active_ == -1) {
    SetActivePlaylist(id);
  }

}

bool PlaylistManager::New(const QString &name, const SongList &songs, const QString &special_type) {

  if (name.isNull()) return false;

  const int id = playlist_backend_->CreatePlaylist(name, special_type);
  if (id == -1) {
    Q_EMIT Error(tr("Couldn't create playlist"));
    return false;
  }

  Playlist *playlist = AddPlaylist(id, name, special_type, QString(), false);
  playlist->InsertSongsOrCollectionItems(songs);

  SetCurrentPlaylist(id);

  // If the name is just "Playlist", append the id
  if (name == tr("Playlist")) {
    Rename(id, QStringLiteral("%1 %2").arg(name, QString::number(id)));
  }

  return true;

}

void PlaylistManager::Load(const QString &filename) {

  QFileInfo fileinfo(filename);

  const int id = playlist_backend_->CreatePlaylist(fileinfo.completeBaseName(), QString());

  if (id == -1) {
    Q_EMIT Error(tr("Couldn't create playlist"));
    return;
  }

  Playlist *playlist = AddPlaylist(id, fileinfo.completeBaseName(), QString(), QString(), false);

  playlist->InsertUrls(QList<QUrl>() << QUrl::fromLocalFile(filename));

}

void PlaylistManager::Save(const int id, const QString &playlist_name, const QString &filename, const PlaylistSettings::PathType path_type) {

  ExportPlaylist(id, playlist_name, filename, path_type, PlaylistParser::SaveMode::SingleFile);

}

void PlaylistManager::ExportPlaylist(const int id, const QString &playlist_name, const QString &filename, const PlaylistSettings::PathType path_type, const PlaylistParser::SaveMode mode) {

  if (IsAlbumPlaylist(id) || (id < 0 && !playlists_.contains(id))) return;

  Playlist *playlist = nullptr;
  if (playlists_.contains(id)) {
    playlist = playlists_.value(id).p;
  }
  else if (closed_playlists_.contains(id)) {
    playlist = closed_playlists_.value(id).playlist;
  }

  const QFileInfo output(filename);
  const ExportKey destination{output.fileName().normalized(QString::NormalizationForm_C).toCaseFolded(), QDir::cleanPath(output.absoluteFilePath())};
  // A superseded export may be waiting for a CUE sheet on a network share.
  if (auto *previous = pending_exports_.take(destination).watcher) previous->cancel();

  // Cache the directory ID when queuing an export. A later save through a
  // linked directory can then supersede it without probing old network paths.
  const bool ready = playlist && !playlist->has_unrestored_items();
  const QByteArray directory = ready && pending_exports_.isEmpty() ? QByteArray() : Utilities::DirectoryKey(output.absolutePath());
  QMap<ExportKey, QPointer<QFutureWatcher<SongList>>> possible_aliases;
  auto it = pending_exports_.lowerBound({destination.first, QString()});
  while (it != pending_exports_.end() && it.key().first == destination.first) {
    const QFileInfo previous(it.key().second);
    if (previous.absolutePath() == output.absolutePath() || (!directory.isEmpty() && it->directory == directory)) {
      if (previous.fileName() == output.fileName()) {
        it->watcher->cancel();
        it = pending_exports_.erase(it);
        continue;
      }
      possible_aliases.insert(it.key(), it->watcher);
    }
    ++it;
  }
  const auto write_file = [this, playlist_name, filename, path_type, mode, possible_aliases](const SongList &songs) {
    parser_->Save(playlist_name, songs, filename, path_type, mode);
    // Only the filesystem can tell whether case variants are the same entry.
    // The new file may not have existed when the request was queued.
    for (auto alias = possible_aliases.cbegin(); alias != possible_aliases.cend(); ++alias) {
      if (!alias.value() || pending_exports_.value(alias.key()).watcher != alias.value()) continue;
      const QString other = QFileInfo(filename).absoluteDir().filePath(QFileInfo(alias.key().second).fileName());
      if (Utilities::CompareFiles(filename, other) == Utilities::FileIdentity::Same) {
        pending_exports_.take(alias.key()).watcher->cancel();
      }
    }
  };
  const SongList current_songs = playlist ? PlaylistBackend::SongsForExport(playlist->GetAllItems()) : SongList();
  if (ready) {
    write_file(current_songs);
    return;
  }

  // Queue the database read before a later clear or close. A restoring
  // playlist contains only the tracks added since the read began.
  QFutureWatcher<SongList> *watcher = new QFutureWatcher<SongList>(this);
  ++pending_file_saves_;
  pending_exports_.insert(destination, {directory, watcher});
  const auto complete = [this, watcher, current_songs, destination, write_file]() {
    // A superseded export may still be queued behind a blocked CUE read.
    // Retire it on cancellation without counting its eventual finish twice.
    QObject::disconnect(watcher, nullptr, this, nullptr);
    const auto finished = qScopeGuard([this]() {
      if (--pending_file_saves_ == 0) CheckPendingPlaylistsSaved();
    });
    watcher->deleteLater();
    if (pending_exports_.value(destination).watcher != watcher) return;
    pending_exports_.remove(destination);
    if (watcher->isCanceled() || watcher->future().resultCount() == 0) return;
    write_file(watcher->result() + current_songs);
  };
  QObject::connect(watcher, &QFutureWatcher<SongList>::canceled, this, complete);
  QObject::connect(watcher, &QFutureWatcher<SongList>::finished, this, complete);
  watcher->setFuture(playlist_backend_->GetPlaylistSongsAsync(id));

}

void PlaylistManager::SaveWithUI(const int id, const QString &playlist_name) {

  const int actual_id = id == -1 ? current_id() : id;
  if (IsAlbumPlaylist(actual_id) || (actual_id < 0 && !playlists_.contains(actual_id))) return;
  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  QString last_save_filter = s.value(PlaylistSettings::kLastSaveFilter, parser()->default_filter()).toString();
  QString last_save_path = s.value(PlaylistSettings::kLastSavePath, QDir::homePath()).toString();
  QString last_save_extension = s.value(PlaylistSettings::kLastSaveExtension, parser()->default_extension()).toString();
  s.endGroup();

  // The saved filter can be from before each extension had its own filter, then use the filter for the last extension.
  const QString filters = parser()->filters(PlaylistParser::Type::Save);
  if (!filters.split(u";;"_s).contains(last_save_filter)) {
    last_save_filter = parser()->save_filter(last_save_extension);
    if (last_save_filter.isEmpty()) last_save_filter = parser()->default_filter();
  }

  QString suggested_filename = playlist_name;
  QString filename = last_save_path + QLatin1Char('/') + suggested_filename.remove(u'/').remove(QRegularExpression(QLatin1String(kProblematicCharactersRegex), QRegularExpression::CaseInsensitiveOption)) + QLatin1Char('.') + last_save_extension;

  QFileInfo fileinfo;
  Q_FOREVER {
    filename = GetSaveFileName(filename, filters, &last_save_filter);
    if (filename.isEmpty()) return;
    fileinfo.setFile(filename);

    // A playlist extension that was entered is kept, without one, add the extension of the selected filter.
    const QString filter_extension = parser()->save_extension(last_save_filter);
    if (!filter_extension.isEmpty() && !parser_->ParserForExtension(PlaylistParser::Type::Save, fileinfo.suffix())) {
      filename += QLatin1Char('.') + filter_extension;
      fileinfo.setFile(filename);
      // The file dialog only asked about replacing the file it returned.
      if (fileinfo.exists() && QMessageBox::question(nullptr, tr("Save playlist", "Title of the playlist save dialog."), tr("%1 already exists. Do you want to replace it?").arg(fileinfo.fileName()), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        continue;
      }
    }

    ParserBase *parser = parser_->ParserForExtension(PlaylistParser::Type::Save, fileinfo.suffix());
    if (parser) {
      // Remember the filter of the extension that is saved, it differs from the selected filter when another playlist extension was entered.
      const QString saved_filter = parser_->save_filter(fileinfo.suffix());
      if (!saved_filter.isEmpty()) last_save_filter = saved_filter;
      break;
    }
    QMessageBox::warning(nullptr, tr("Unknown playlist extension"), tr("Unknown file extension for playlist."));
  }

  s.beginGroup(PlaylistSettings::kSettingsGroup);
  PlaylistSettings::PathType path_type = static_cast<PlaylistSettings::PathType>(s.value(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::kDefaultPathType)).toInt());
  s.endGroup();
  if (path_type == PlaylistSettings::PathType::Ask_User) {
    PlaylistSaveOptionsDialog optionsdialog;
    optionsdialog.setModal(true);
    if (optionsdialog.exec() != QDialog::Accepted) return;
    path_type = optionsdialog.path_type();
  }

  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kLastSaveFilter, last_save_filter);
  s.setValue(PlaylistSettings::kLastSavePath, fileinfo.path());
  s.setValue(PlaylistSettings::kLastSaveExtension, fileinfo.suffix());
  s.endGroup();

  Save(actual_id, playlist_name, filename, path_type);

}

QString PlaylistManager::GetSaveFileName(const QString &filename, const QString &filters, QString *selected_filter) const {

  QFileDialog dialog(nullptr, tr("Save playlist", "Title of the playlist save dialog."));
#ifdef Q_OS_MACOS
  // The native macOS save dialog ignores the filters, so the playlist format couldn't be selected.
  // The option has to be set before the other properties.
  dialog.setOption(QFileDialog::DontUseNativeDialog);
#endif
  dialog.setAcceptMode(QFileDialog::AcceptSave);
  dialog.setFileMode(QFileDialog::AnyFile);
  dialog.setNameFilters(filters.split(u";;"_s));
  dialog.selectNameFilter(*selected_filter);
  const QFileInfo fileinfo(filename);
  dialog.setDirectory(fileinfo.path());
  dialog.selectFile(fileinfo.fileName());

  // The extension decides the format, so change it to the extension of the filter when another filter is selected.
  // Once the dialog is closed, it can't be told whether an extension was entered or kept, so this has to be done while the dialog is shown.
  QObject::connect(&dialog, &QFileDialog::filterSelected, &dialog, [this, &dialog](const QString &filter) {
    const QString extension = parser_->save_extension(filter);
    const QString current_filename = dialog.selectedFiles().value(0);
    if (extension.isEmpty() || current_filename.isEmpty()) return;
    const QFileInfo current_fileinfo(current_filename);
    if (current_fileinfo.suffix().compare(extension, Qt::CaseInsensitive) == 0) return;
    const QString basename = parser_->ParserForExtension(PlaylistParser::Type::Save, current_fileinfo.suffix()) ? current_fileinfo.completeBaseName() : current_fileinfo.fileName();
    dialog.selectFile(basename + QLatin1Char('.') + extension);
  });

  if (dialog.exec() != QDialog::Accepted) return QString();

  *selected_filter = dialog.selectedNameFilter();

  return dialog.selectedFiles().value(0);

}

void PlaylistManager::Rename(const int id, const QString &new_name) {

  if (id < 0 || IsAlbumPlaylist(id)) return;
  // Using operator[] below would add an entry without a playlist for an id that is not open.
  if (!playlists_.contains(id)) {
    qLog(Error) << "Can't rename playlist" << id << "since it is not open";
    return;
  }

  playlist_backend_->RenamePlaylist(id, new_name);
  playlists_[id].name = new_name;

  Q_EMIT PlaylistRenamed(id, new_name);

}

void PlaylistManager::Favorite(const int id, const bool favorite) {

  if (id < 0 || IsAlbumPlaylist(id)) return;
  if (playlists_.contains(id)) {
    // If playlists_ contains this playlist, its means it's opened: star or unstar it.
    if (!playlist_backend_->FavoritePlaylist(id, favorite)) {
      // The star in the tab changes before the database write.
      Q_EMIT PlaylistFavorited(id, playlists_.value(id).p->is_favorite());
      return;
    }
    playlists_[id].p->set_favorite(favorite);
  }
  else {
    Q_ASSERT(!favorite);
    // Otherwise it means user wants to remove this playlist from the left panel,
    // while it's not visible in the playlist tabbar either, because it has been closed: delete it.
    // The removal is queued first, deleting the playlist finishes saving the pending changes when exiting.
    playlist_backend_->RemovePlaylistAsync(id);
    DeleteClosedPlaylist(id);
  }
  Q_EMIT PlaylistFavorited(id, favorite);

}

bool PlaylistManager::Close(const int id) {

  return ClosePlaylist(id, false);

}

bool PlaylistManager::ClosePlaylist(const int id, const bool delete_playlist) {

  // Won't allow removing the last playlist
  if (IsAlbumPlaylist(id) || playlist_ids().count() <= 1 || !playlists_.contains(id)) return false;

  int next_id = -1;
  const QList<int> playlist_ids = this->playlist_ids();
  for (const int possible_next_id : playlist_ids) {
    if (possible_next_id != id) {
      next_id = possible_next_id;
      break;
    }
  }
  if (next_id == -1) return false;

  if (id == active_) SetActivePlaylist(next_id);
  if (id == current_) SetCurrentPlaylist(next_id);
  if (id == last_playlist_) last_playlist_ = next_id;

  Data data = playlists_.take(id);
  Q_EMIT PlaylistClosed(id);

  if (delete_playlist || !data.p->is_favorite()) {
    // The pending changes are not saved, the playlist is removed.
    playlist_backend_->RemovePlaylistAsync(id);
    Q_EMIT PlaylistDeleted(id);
    PlaylistLoadingFinished(data.p);
    delete data.p;
  }
  else {
    // A favorite playlist is kept, save the changes waiting for the save timer, the timer is deleted with the playlist.
    KeepClosedPlaylistUntilSaved(id, data.p);
  }

  return true;

}

void PlaylistManager::UnregisterPlaylist(Playlist *playlist) {

  // Report cancellation while the status connection is still present, then release all in-flight callbacks.
  playlist->CancelRescanItems();
  QObject::disconnect(playlist, &Playlist::CurrentSongChanged, this, &PlaylistManager::CurrentSongChanged);
  QObject::disconnect(playlist, &Playlist::CurrentSongMetadataChanged, this, &PlaylistManager::CurrentSongMetadataChanged);
  QObject::disconnect(playlist, &Playlist::PlaylistChanged, this, &PlaylistManager::OneOfPlaylistsChanged);
  QObject::disconnect(playlist, &Playlist::QueueChanged, this, &PlaylistManager::OneOfPlaylistsQueueChanged);
  QObject::disconnect(playlist, &Playlist::PlaylistChanged, this, &PlaylistManager::UpdateSummaryText);
  QObject::disconnect(playlist, &Playlist::EditingFinished, this, &PlaylistManager::EditingFinished);
  QObject::disconnect(playlist, &Playlist::Error, this, &PlaylistManager::Error);
  QObject::disconnect(playlist, &Playlist::StatusMessage, this, &PlaylistManager::StatusMessage);
  QObject::disconnect(playlist, &Playlist::PlayRequested, this, &PlaylistManager::PlayRequested);
  QObject::disconnect(playlist, &Playlist::Rename, this, &PlaylistManager::Rename);
  QObject::disconnect(playlist, &Playlist::PlaylistItemsAdded, this, &PlaylistManager::PlaylistItemsAdded);
  QObject::disconnect(playlist, &Playlist::PlaylistItemsRemoved, this, &PlaylistManager::PlaylistItemsRemoved);
  QObject::disconnect(playlist, &Playlist::PlaylistItemMetadataChanged, this, &PlaylistManager::PlaylistItemMetadataChanged);
  QObject::disconnect(playlist_container_->view(), &PlaylistView::ColumnAlignmentChanged, playlist, &Playlist::SetColumnAlignment);
  QObject::disconnect(&*current_albumcover_loader_, &CurrentAlbumCoverLoader::AlbumCoverLoaded, playlist, &Playlist::AlbumCoverLoaded);

}

void PlaylistManager::KeepClosedPlaylistUntilSaved(const int id, Playlist *playlist) {

  // The playlist isn't used until it's opened again, also not when its restore finishes.
  // The connections for saving the pending changes when exiting are kept, the playlist can be closed while waiting for it to be restored.
  UnregisterPlaylist(playlist);
  playlist->set_closed(true);

  // It's deleted with the playlist manager when exiting before it's saved.
  playlist->setParent(this);
  closed_playlists_.insert(id, ClosedPlaylist{playlist, 0, 0, QMetaObject::Connection()});
  playlist->RetryFailedRestore();
  SaveClosedPlaylist(id, playlist);

}

void PlaylistManager::SaveClosedPlaylist(const int id, Playlist *playlist) {

  auto it = closed_playlists_.find(id);
  if (it == closed_playlists_.end() || it->playlist != playlist) return;

  if (!playlist->is_restoring()) playlist->SavePending();
  if (playlist->is_restoring() || playlist->has_pending_inserts()) {
    // Saving may start a fresh restore. Recheck both operations after each
    // completion, including when a loader inserts more tracks during a save.
    const auto finished = playlist->is_restoring() ? &Playlist::RestoreDone : &Playlist::PendingInsertsFinished;
    it->wait_connection = QObject::connect(playlist, finished, this, [this, id, playlist]() { SaveClosedPlaylist(id, playlist); }, Qt::SingleShotConnection);
    return;
  }

  // Reopening before the queued writes finish must reuse this playlist.
  it->save_sequence = ++save_sequence_;
  it->save_generation = playlist->save_generation();
  playlist_backend_->NotifyPlaylistSavedAsync(id, it->save_sequence);

}

void PlaylistManager::ClosedPlaylistSaved(const int id, const quint64 sequence) {

  // The playlist could have been opened, and closed again, since the notification was queued.
  QMap<int, ClosedPlaylist>::iterator it = closed_playlists_.find(id);
  if (it == closed_playlists_.end() || it->save_sequence != sequence) return;

  Playlist *playlist = it->playlist;

  // It can have changed after the save was queued, like when songs which were still loading finished loading.
  // A newer save can already be queued behind this notification, the database doesn't have those changes yet, so a new notification is queued behind it.
  if (playlist->is_restoring() || playlist->has_pending_inserts() || playlist->has_pending_save() || playlist->save_generation() != it->save_generation) {
    SaveClosedPlaylist(id, playlist);
    return;
  }

  closed_playlists_.erase(it);
  playlist->deleteLater();

}

void PlaylistManager::DeleteClosedPlaylist(const int id) {

  if (!closed_playlists_.contains(id)) return;

  // The changes are not saved, the playlist is removed, the save which is already queued runs before the removal.
  // It's deleted now, so a restore which finishes later can't save it, the playlist could have been removed and its ID reused by then.
  // When exiting, the playlist being deleted counts as saved, so the removal has to be queued before.
  const ClosedPlaylist closed_playlist = closed_playlists_.take(id);
  QObject::disconnect(closed_playlist.wait_connection);
  PlaylistLoadingFinished(closed_playlist.playlist);
  delete closed_playlist.playlist;

}

void PlaylistManager::Delete(const int id) {

  ClosePlaylist(id, true);

}

void PlaylistManager::OneOfPlaylistsChanged() {
  Q_EMIT PlaylistChanged(qobject_cast<Playlist*>(sender()));
}

void PlaylistManager::OneOfPlaylistsQueueChanged() {
  Q_EMIT QueueChanged(qobject_cast<Playlist*>(sender()));
}

void PlaylistManager::SetCurrentPlaylist(const int id) {

  Q_ASSERT(playlists_.contains(id));
  if (!playlists_.contains(id)) return;

  // Save the scroll position for the current playlist.
  if (playlists_.contains(current_)) {
    playlists_[current_].scroll_position = playlist_container_->view()->verticalScrollBar()->value();
  }

  current_ = id;
  if (IsAlbumPlaylist(id)) album_preview_ = id;
  else last_playlist_ = id;
  Q_EMIT CurrentChanged(current(), playlists_.value(id).scroll_position);
  UpdateSummaryText();

}

void PlaylistManager::SetActivePlaylist(const int id) {

  Q_ASSERT(playlists_.contains(id));
  if (!playlists_.contains(id)) return;

  // Kinda a hack: unset the current item from the old active playlist before setting the new one
  if (active_ != -1 && active_ != id) active()->set_current_row(-1);

  active_ = id;

  Q_EMIT ActiveChanged(active());
  RemoveUnusedAlbumPlaylists();

}

void PlaylistManager::SetActiveToCurrent() {

  // Check if we need to update the active playlist.
  // By calling SetActiveToCurrent, the playlist manager emits the signal "ActiveChanged".
  // This signal causes the network remote module to send all playlists to the clients, even if no change happen.
  if (current_id() != active_id()) {
    SetActivePlaylist(current_id());
  }

}

void PlaylistManager::ClearCurrent() {
  if (IsAlbumPlaylist(current_id())) return;
  current()->Clear();
}

void PlaylistManager::ShuffleCurrent() {
  if (IsAlbumPlaylist(current_id())) return;
  current()->Shuffle();
}

void PlaylistManager::RemoveDuplicatesCurrent() {
  if (IsAlbumPlaylist(current_id())) return;
  current()->RemoveDuplicateSongs();
}

void PlaylistManager::RemoveUnavailableCurrent() {
  if (IsAlbumPlaylist(current_id())) return;
  current()->RemoveUnavailableSongs();
}

void PlaylistManager::SetActivePlaying() { active()->Playing(); }

void PlaylistManager::SetActivePaused() { active()->Paused(); }

void PlaylistManager::SetActiveStopped() { active()->Stopped(); }

void PlaylistManager::ChangePlaylistOrder(const QList<int> &ids) {

  // Only real tabs opened in this session can be closed. A playlist that
  // couldn't be read at startup must remain open for the next launch.
  QSet<int> closed = opened_playlist_ids_;
  QSet<int> open;
  for (const int id : playlist_ids()) {
    closed.remove(id);
    open.insert(id);
  }
  QList<int> regular_ids;
  for (const int id : ids) {
    if (open.remove(id)) regular_ids << id;
  }
  playlist_backend_->SetPlaylistOrder(regular_ids, closed.values());

}

void PlaylistManager::UpdateSummaryText() {

  int tracks = current()->rowCount();
  quint64 nanoseconds = 0;
  int selected = 0;

  // Get the length of the selected tracks
  const QItemSelection ranges = playlists_.value(current_id()).selection;
  for (const QItemSelectionRange &range : ranges) {
    if (!range.isValid()) continue;

    selected += range.bottom() - range.top() + 1;
    for (int i = range.top(); i <= range.bottom(); ++i) {
      qint64 length = range.model()->index(i, static_cast<int>(Playlist::Column::Length)).data().toLongLong();
      if (length > 0) {
        nanoseconds += length;
      }
    }
  }

  QString summary;
  if (selected > 1) {
    summary += tr("%1 selected of").arg(selected) + QLatin1Char(' ');
  }
  else {
    nanoseconds = current()->GetTotalLength();
  }

  summary += tr("%n track(s)", "", tracks);

  if (nanoseconds > 0) {
    summary += u" · "_s + Utilities::WordyTimeNanosec(nanoseconds);
  }

  Q_EMIT SummaryTextChanged(summary);

}

void PlaylistManager::SelectionChanged(const QItemSelection &selection) {
  playlists_[current_id()].selection = selection;
  UpdateSummaryText();
}

void PlaylistManager::UpdateCollectionSongs(const SongList &songs) {

  // Only SongsMoved can change the file or its collection directory.
  ApplyCollectionChanges(songs, songs);

}

void PlaylistManager::ApplyCollectionChanges(const SongList &before, const SongList &after) {

  if (before.size() != after.size()) return;

  // The closed playlists which are kept until they're saved are updated too, they're used again when they're opened before that.
  QList<Playlist*> playlists = GetAllPlaylists();
  for (const ClosedPlaylist &closed_playlist : std::as_const(closed_playlists_)) {
    playlists << closed_playlist.playlist;
  }

  QHash<int, Playlist::CollectionSongChange> changes;
  changes.reserve(after.size());
  for (qsizetype i = 0; i < after.size(); ++i) {
    const Song &song = after.at(i);
    if (!song.is_linked_collection_song() || song.id() == -1 || song.id() != before.at(i).id()) continue;
    const Playlist::CollectionSongChange change{before.at(i), song};
    changes.insert(song.id(), change);
    for (Playlist *playlist : std::as_const(playlists)) {
      const PlaylistItemPtrList items = playlist->collection_items(song.source(), song.id());
      for (const PlaylistItemPtr &item : items) {
        if (!change.Matches(item->OriginalMetadata())) continue;
        playlist->UpdateItemMetadata(item, song, false);
      }
    }
  }

  if (!changes.isEmpty()) {
    for (Playlist *playlist : std::as_const(playlists)) {
      playlist->UpdatePendingCollectionSongs(changes);
    }
  }

}

// When Player has processed the new song chosen by the user...
void PlaylistManager::SongChangeRequestProcessed(const QUrl &url, const bool valid) {

  const QList<Playlist*> playlists = GetAllPlaylists();
  for (Playlist *playlist : playlists) {
    if (playlist->ApplyValidityOnCurrentSong(url, valid)) {
      return;
    }
  }

}

void PlaylistManager::InsertUrls(const int id, const QList<QUrl> &urls, const int pos, const bool play_now, const bool enqueue, const bool signal) {

  if (IsAlbumPlaylist(id)) return;
  Q_ASSERT(playlists_.contains(id));

  playlists_.constFind(id)->p->InsertUrls(urls, pos, play_now, enqueue, /*enqueue_next=*/false, signal);

}

void PlaylistManager::InsertSongs(const int id, const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool signal) {

  if (IsAlbumPlaylist(id)) return;
  Q_ASSERT(playlists_.contains(id));

  playlists_.constFind(id)->p->InsertSongs(songs, pos, play_now, enqueue, /*enqueue_next=*/false, signal);

}

void PlaylistManager::RemoveItemsWithoutUndo(const int id, const QList<int> &indices) {

  if (IsAlbumPlaylist(id)) return;
  Q_ASSERT(playlists_.contains(id));

  playlists_.constFind(id)->p->RemoveItemsWithoutUndo(indices);

}

void PlaylistManager::RemoveCurrentSong() const {
  if (IsAlbumPlaylist(active_id())) return;
  active()->removeRows(active()->current_index().row(), 1);
}

void PlaylistManager::RemoveDeletedSongs() {

  const QList<Playlist*> playlists = GetAllPlaylists();
  for (Playlist *playlist : playlists) {
    playlist->RemoveDeletedSongs();
  }

}

void PlaylistManager::Open(const int id) {

  if (id < 0) return;
  if (playlists_.contains(id)) {
    return;
  }

  const PlaylistBackend::Playlist &p = playlist_backend_->GetPlaylist(id);
  if (p.id != id) {
    return;
  }

  // A closed favorite playlist which isn't saved yet is used again, the database doesn't have its pending changes yet.
  if (closed_playlists_.contains(id)) {
    const ClosedPlaylist closed_playlist = closed_playlists_.take(id);
    // It saves its own pending changes now, also when it's restoring.
    QObject::disconnect(closed_playlist.wait_connection);
    closed_playlist.playlist->setParent(nullptr);
    closed_playlist.playlist->set_closed(false);
    // The playlist could have been moved to another folder while it was closed, that's only stored in the database.
    closed_playlist.playlist->set_ui_path(p.ui_path);
    RegisterPlaylist(closed_playlist.playlist, p.id, p.name, p.favorite);
    return;
  }

  AddPlaylist(p.id, p.name, p.special_type, p.ui_path, p.favorite);

}

void PlaylistManager::SetCurrentOrOpen(const int id) {

  Open(id);
  if (!playlists_.contains(id)) {
    Q_EMIT Error(tr("Couldn't open playlist"));
    return;
  }
  SetCurrentPlaylist(id);

}

bool PlaylistManager::IsPlaylistOpen(const int id) {
  return playlists_.contains(id);
}

void PlaylistManager::PlaySmartPlaylist(PlaylistGeneratorPtr generator, bool as_new, bool clear) {

  if (!as_new && IsAlbumPlaylist(current_id())) ShowPlaylists();
  if (as_new && !New(generator->name())) return;

  if (clear) {
    current()->Clear();
  }

  current()->InsertSmartPlaylist(generator);

}

void PlaylistManager::RateCurrentSong(const float rating) {
  active()->RateSong(active()->current_index(), rating);
}

void PlaylistManager::RateCurrentSong2(const int rating) {
  RateCurrentSong(static_cast<float>(rating) / 5.0F);
}

void PlaylistManager::SaveAllPlaylists() {

  SavePlaylistsDialog dialog(parser()->file_extensions(PlaylistParser::Type::Save), parser()->default_extension());
  if (dialog.exec() != QDialog::Accepted) {
    return;
  }

  const QString path = dialog.path();
  if (path.isEmpty() || !QFileInfo(path).isDir()) return;

  QString extension = dialog.extension();
  if (extension.isEmpty()) extension = parser()->default_extension();

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  PlaylistSettings::PathType path_type = static_cast<PlaylistSettings::PathType>(s.value(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::kDefaultPathType)).toInt());
  s.endGroup();
  if (path_type == PlaylistSettings::PathType::Ask_User) {
    PlaylistSaveOptionsDialog optionsdialog;
    optionsdialog.setModal(true);
    if (optionsdialog.exec() != QDialog::Accepted) return;
    path_type = optionsdialog.path_type();
  }

  static const QRegularExpression regex_invalid_dir_characters(QString::fromLatin1(kInvalidDirCharactersRegex));
  static const QRegularExpression regex_problematic_characters(QLatin1String(kProblematicCharactersRegex), QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression regex_control_characters(u"[\\x00-\\x1F]"_s);
  // Windows doesn't allow these device names as filenames, also not with an extension, so "CON.m3u" can't be created.
  // This includes the superscript digits ¹, ² and ³ (U+00B9, U+00B2, U+00B3) after COM and LPT.
  static const QRegularExpression regex_windows_reserved_names(u"^(CON|PRN|AUX|NUL|COM[0-9\\x{00B9}\\x{00B2}\\x{00B3}]|LPT[0-9\\x{00B9}\\x{00B2}\\x{00B3}])(\\.|$)"_s, QRegularExpression::CaseInsensitiveOption);

  // Playlists can have the same name, use a unique filename for each, so they don't overwrite each other.
  // Compared case and normalization insensitive, since the filesystem might be, for example "é" can be one or two characters.
  const auto filename_key = [](const QString &filename) { return filename.normalized(QString::NormalizationForm_C).toCaseFolded(); };
  QSet<QString> filename_keys;

  // Most filesystems limit a filename to 255 bytes, or 255 UTF-16 characters, which a UTF-8 length of 255 bytes is also within.
  // Shorten the name, leaving room for the extension and the number added to make it unique, without splitting a surrogate pair.
  constexpr qsizetype kMaxFilenameBytes = 255;
  const qsizetype extension_bytes = 1 + extension.toUtf8().size();
  const auto shorten_filename = [](const QString &filename, const qsizetype max_bytes) {
    qsizetype bytes = 0;
    qsizetype i = 0;
    while (i < filename.size()) {
      const char16_t c = filename.at(i).unicode();
      const bool surrogate_pair = QChar::isHighSurrogate(c) && i + 1 < filename.size() && filename.at(i + 1).isLowSurrogate();
      const qsizetype char_bytes = surrogate_pair ? 4 : c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
      if (bytes + char_bytes > max_bytes) break;
      bytes += char_bytes;
      i += surrogate_pair ? 2 : 1;
    }
    return filename.left(i).trimmed();
  };
  struct PlaylistFile {
    QPointer<Playlist> playlist;
    QString name;
    QString filepath;
    bool existed;
  };
  QList<PlaylistFile> playlist_files;
  playlist_files.reserve(playlists_.count());
  QStringList existing_filenames;
  for (const Data &data : std::as_const(playlists_)) {
    if (data.album) continue;

    // The playlist name can contain characters that are not valid in a filename, a "/" would point to a directory that doesn't exist.
    QString filename = data.name;
    filename.remove(regex_invalid_dir_characters).remove(regex_problematic_characters).remove(regex_control_characters);
    filename = filename.trimmed();
    while (filename.startsWith(QLatin1String(kInvalidPrefixCharacters))) {
      filename = filename.mid(1).trimmed();
    }
    if (filename.isEmpty()) {
      filename = tr("Playlist");
    }
    // Done on all platforms, since the playlists can be copied to Windows.
    filename.replace(regex_windows_reserved_names, u"\\1_\\2"_s);

    QString unique_filename = shorten_filename(filename, kMaxFilenameBytes - extension_bytes);
    for (int i = 2; filename_keys.contains(filename_key(unique_filename)); ++i) {
      const QString suffix = QStringLiteral(" (%1)").arg(i);
      unique_filename = shorten_filename(filename, kMaxFilenameBytes - extension_bytes - suffix.size()) + suffix;
    }
    filename_keys << filename_key(unique_filename);

    const QFileInfo file(QDir(path), unique_filename + QLatin1Char('.') + extension);
    if (file.isSymLink() || (file.exists() && !file.isFile())) {
      Q_EMIT Error(tr("Cannot replace %1. Choose a folder without links or directories named like playlists.").arg(file.absoluteFilePath()));
      return;
    }
    const bool existed = file.exists();
    if (existed) existing_filenames << file.fileName();
    playlist_files << PlaylistFile{data.p, data.name, file.absoluteFilePath(), existed};
  }

  // Ask once before starting any export, including exports to new files.
  if (!existing_filenames.isEmpty()) {
    const int count = static_cast<int>(existing_filenames.size());
    const QString text = count == 1 ? tr("%1 already exists. Do you want to replace it?").arg(existing_filenames.first()) : tr("%n files already exist. Do you want to replace them?", "", count);
    QMessageBox question(QMessageBox::Question, tr("Save playlists"), text, QMessageBox::Yes | QMessageBox::No, playlist_container_);
    question.setTextFormat(Qt::PlainText);
    question.setDefaultButton(QMessageBox::No);
    if (count > 1) question.setDetailedText(existing_filenames.join(u'\n'));
    if (question.exec() != QMessageBox::Yes) return;
  }

  for (const PlaylistFile &file : std::as_const(playlist_files)) {
    // A tab may have closed or been replaced while the question was open.
    if (!file.playlist || playlist(file.playlist->id()) != file.playlist) continue;
    const auto mode = file.existed ? PlaylistParser::SaveMode::ReplaceExisting : PlaylistParser::SaveMode::CreateNew;
    ExportPlaylist(file.playlist->id(), file.name, file.filepath, path_type, mode);
  }

}
