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

#include <memory>

#include <QtGlobal>
#include <QObject>
#include <QThread>
#include <QList>
#include <QUrl>
#include <QSettings>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>

#include "core/taskmanager.h"
#include "core/database.h"
#include "core/thread.h"
#include "core/song.h"
#include "core/logging.h"
#include "core/settings.h"
#include "tagger/taggerclient.h"
#include "utilities/threadutils.h"
#include "collectionmanager.h"
#include "collectionwatcher.h"
#include "collectionbackend.h"
#include "collectionmodel.h"
#include "collectionfilter.h"
#include "collectionlist.h"
#include "collectiondirectory.h"
#include "collectiondirectorymodel.h"
#include "constants/collectionsettings.h"

using std::make_shared;

const char *CollectionManager::kSongsTable = "songs";
const char *CollectionManager::kDirsTable = "directories";
const char *CollectionManager::kSubdirsTable = "subdirectories";

CollectionManager::CollectionManager(const SharedPtr<Database> database,
                                     const SharedPtr<TaskManager> task_manager,
                                     const SharedPtr<TaggerClient> tagger_client,
                                     const SharedPtr<AlbumCoverLoader> albumcover_loader,
                                     QObject *parent)
    : QObject(parent),
      task_manager_(task_manager),
      tagger_client_(tagger_client),
      backend_(nullptr),
      model_(nullptr),
      collection_list_(nullptr),
      watcher_(nullptr),
      watcher_thread_(nullptr),
      original_thread_(thread()),
      save_playcounts_to_files_(false),
      save_ratings_to_files_(false),
      save_lyrics_to_files_(false),
      abort_sync_playcount_and_rating_(false),
      sync_playcount_and_rating_pending_(false),
      lyrics_saves_running_(0),
      exiting_(false),
      exit_backend_after_lyrics_saves_(false),
      backend_exiting_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  backend_ = make_shared<CollectionBackend>();
  backend()->moveToThread(database->thread());
  qLog(Debug) << &*backend_ << "moved to thread" << database->thread();

  backend_->Init(database, task_manager, Song::Source::Collection, QLatin1String(kSongsTable), QLatin1String(kDirsTable), QLatin1String(kSubdirsTable));

  model_ = new CollectionModel(backend_, albumcover_loader, this);

  collection_list_ = new CollectionList(this);
  QObject::connect(collection_list_, &CollectionList::Changed, this, &CollectionManager::UpdateCollectionFilter);
  QObject::connect(collection_list_, &CollectionList::CurrentChanged, this, &CollectionManager::UpdateCollectionFilter);
  QObject::connect(model_->directory_model(), &QAbstractItemModel::rowsInserted, this, &CollectionManager::UpdateCollectionFilter);
  QObject::connect(model_->directory_model(), &QAbstractItemModel::rowsRemoved, this, &CollectionManager::UpdateCollectionFilter);
  UpdateCollectionFilter();

  full_rescan_revisions_[21] = tr("Support for sort tags artist, album, album artist, title, composer and performer");
  full_rescan_revisions_[26] = tr("Support for synchronized lyrics");
  full_rescan_revisions_[27] = tr("Support for synchronized lyrics from LRC files");

  ReloadSettings();

}

CollectionManager::~CollectionManager() {

  // Normally already done by Exit(), the sync must not outlive this object.
  abort_sync_playcount_and_rating_ = true;
  sync_playcount_and_rating_future_.waitForFinished();

  if (watcher_) {
    watcher_->Abort();
    watcher_->deleteLater();
  }
  if (watcher_thread_) {
    watcher_thread_->exit();
    watcher_thread_->wait(5000);
  }

}

void CollectionManager::Init() {

  watcher_ = new CollectionWatcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher_thread_ = new Thread(this);
  watcher_thread_->setObjectName(watcher_->objectName());

  watcher_thread_->SetIoPriority(Utilities::IoPriority::IOPRIO_CLASS_IDLE);

  watcher_->moveToThread(watcher_thread_);

  qLog(Debug) << watcher_ << "moved to thread" << watcher_thread_;

  watcher_thread_->start(QThread::IdlePriority);

  // A worker can start and finish before the main thread handles either
  // notification. Interrupt the scanner before that worker starts moving files.
  QObject::connect(&*task_manager_, &TaskManager::PauseCollectionWatchers, watcher_, [tasks = task_manager_.get(), watcher = watcher_]() {
    if (tasks->BlocksCollectionScans()) watcher->SetRescanPausedAsync(true);
  }, Qt::DirectConnection);
  QObject::connect(&*task_manager_, &TaskManager::PauseCollectionWatchers, this, &CollectionManager::UpdateWatcherPaused);
  QObject::connect(&*task_manager_, &TaskManager::ResumeCollectionWatchers, this, &CollectionManager::UpdateWatcherPaused);
  QObject::connect(&*backend_, &CollectionBackend::ResumeCollectionScans, watcher_, &CollectionWatcher::ResumeRescan, Qt::QueuedConnection);

  QObject::connect(&*backend_, &CollectionBackend::Error, this, &CollectionManager::Error);
  QObject::connect(&*backend_, &CollectionBackend::DirectoryAdded, watcher_, &CollectionWatcher::AddDirectory);
  QObject::connect(&*backend_, &CollectionBackend::DirectoryDeleted, watcher_, &CollectionWatcher::RemoveDirectory);
  QObject::connect(&*backend_, &CollectionBackend::SongsRatingChanged, this, &CollectionManager::SongsRatingChanged);
  QObject::connect(&*backend_, &CollectionBackend::SongsStatisticsChanged, this, &CollectionManager::SongsPlaycountChanged);
  QObject::connect(&*backend_, &CollectionBackend::SongsLyricsChanged, this, &CollectionManager::SongsLyricsChanged);

  QObject::connect(watcher_, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(watcher_, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(watcher_, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
  QObject::connect(watcher_, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(watcher_, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(watcher_, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(watcher_, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(watcher_, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  QObject::connect(watcher_, &CollectionWatcher::CompilationsNeedUpdating, &*backend_, &CollectionBackend::CompilationsNeedUpdating);
  QObject::connect(watcher_, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  // A startup scan can report an inaccessible folder before the main window connects.
  QObject::connect(watcher_, &CollectionWatcher::ScanAccessChanged, this, [this](const QString &message) {
    if (message == scan_access_message_) return;
    scan_access_message_ = message;
    Q_EMIT ScanAccessChanged(message);
  });
  // Deliver completion through the same database queue as the scan's changes.
  // Otherwise a fast scan can report completion while the old tags are still stored and displayed.
  // The start goes the same way, so it's received after the result of the scan before it.
  QObject::connect(watcher_, &CollectionWatcher::ManualScanStarted, &*backend_, &CollectionBackend::ManualScanStarted, Qt::QueuedConnection);
  QObject::connect(&*backend_, &CollectionBackend::ManualScanStarted, this, &CollectionManager::ManualScanStarted);
  QObject::connect(watcher_, &CollectionWatcher::ManualScanFinished, &*backend_, &CollectionBackend::ManualScanFinished, Qt::QueuedConnection);
  QObject::connect(&*backend_, &CollectionBackend::ManualScanFinished, this, &CollectionManager::ManualScanFinished);

  // This will start the watcher checking for updates
  backend_->LoadDirectoriesAsync();

}

void CollectionManager::Exit() {

  if (exiting_) return;
  exiting_ = true;

  // The bulk sync uses both the tagger and the database. Drain its last write
  // before flushing saves deferred during playback.
  sync_playcount_and_rating_pending_ = false;
  if (sync_playcount_and_rating_future_.isRunning()) {
    abort_sync_playcount_and_rating_ = true;
    QFutureWatcher<void> *sync_watcher = new QFutureWatcher<void>(this);
    QObject::connect(sync_watcher, &QFutureWatcher<void>::finished, this, [this, sync_watcher]() {
      sync_watcher->deleteLater();
      SavePendingSongSavesAndExit();
    });
    sync_watcher->setFuture(sync_playcount_and_rating_future_);
    return;
  }

  SavePendingSongSavesAndExit();

}

void CollectionManager::SavePendingSongSavesAndExit() {

  // Save the playcounts, ratings and lyrics deferred for the playing song, playback is not stopped when exiting without fadeout.
  // The tagger exits after the collection, so these are saved.
  current_song_url_ = QUrl();
  if (!pending_song_saves_.isEmpty()) {
    SavePendingSongSaves();
  }

  // Queue a round trip through the database thread. Its reply follows the
  // signals from changes queued just before shutdown, including lyric edits.
  QObject::connect(&*backend_, &CollectionBackend::PendingChangesProcessed, this, &CollectionManager::BackendChangesReceived, Qt::QueuedConnection);
  QMetaObject::invokeMethod(&*backend_, &CollectionBackend::PendingChangesProcessed, Qt::QueuedConnection);

}

void CollectionManager::BackendChangesReceived() {

  // The backend exits when the lyrics are saved, since their storage type is updated in the backend.
  exit_backend_after_lyrics_saves_ = true;
  if (lyrics_saves_running_ == 0) {
    ExitBackendAndWatcher();
  }

}

void CollectionManager::ExitBackendAndWatcher() {

  if (backend_exiting_) return;

  backend_exiting_ = true;

  wait_for_exit_ << &*backend_ << watcher_;

  QObject::disconnect(&*backend_, nullptr, watcher_, nullptr);
  QObject::disconnect(watcher_, nullptr, &*backend_, nullptr);

  QObject::connect(&*backend_, &CollectionBackend::ExitFinished, this, &CollectionManager::ExitReceived);
  QObject::connect(watcher_, &CollectionWatcher::ExitFinished, this, &CollectionManager::ExitReceived);
  backend_->ExitAsync();
  watcher_->Abort();
  watcher_->ExitAsync();

}

void CollectionManager::ExitReceived() {

  QObject *obj = sender();
  QObject::disconnect(obj, nullptr, this, nullptr);
  qLog(Debug) << obj << "successfully exited.";
  wait_for_exit_.removeAll(obj);
  CheckExitFinished();

}

void CollectionManager::CheckExitFinished() {

  if (backend_exiting_ && wait_for_exit_.isEmpty()) {
    Q_EMIT ExitFinished();
  }

}

void CollectionManager::LyricsSaveFinished() {

  --lyrics_saves_running_;

  // The database thread must process the storage type updates before it exits.
  if (exit_backend_after_lyrics_saves_ && lyrics_saves_running_ == 0) {
    ExitBackendAndWatcher();
  }

}

quint64 CollectionManager::StartScanRequest(const QString &message) {

  if (!watcher_ || exiting_) {
    Q_EMIT ScanStatusChanged(tr("The collection scanner is not available."), 8000);
    return 0;
  }
  const quint64 request_id = next_scan_request_id_++;
  pending_scans_.insert(request_id);
  Q_EMIT ScanStatusChanged(message, 0);
  return request_id;

}

void CollectionManager::ManualScanStarted(const quint64 request_id) {

  if (!pending_scans_.contains(request_id)) return;

  // The request isn't waiting anymore, the scan shows its progress, so the message only says how many requests are waiting after it.
  running_scans_.insert(request_id);
  const qsizetype waiting = pending_scans_.count() - running_scans_.count();
  Q_EMIT ScanStatusChanged(waiting > 0 ? tr("%n more collection scan request(s) queued.", nullptr, static_cast<int>(waiting)) : QString(), 0);

}

void CollectionManager::ManualScanFinished(const quint64 request_id, const QString &message) {

  if (!pending_scans_.remove(request_id)) return;
  running_scans_.remove(request_id);
  QString status = message;
  if (!pending_scans_.isEmpty()) {
    status += QLatin1Char(' ') + tr("%n scan request(s) still pending.", nullptr, static_cast<int>(pending_scans_.count()));
  }
  Q_EMIT ScanStatusChanged(status, pending_scans_.isEmpty() ? 8000 : 0);

}

void CollectionManager::IncrementalScan() {

  const quint64 request_id = StartScanRequest(tr("Collection update queued…"));
  if (request_id) watcher_->IncrementalScanAsync(request_id);

}

void CollectionManager::FullScan() {

  const quint64 request_id = StartScanRequest(tr("Full collection rescan queued…"));
  if (request_id) watcher_->FullScanAsync(request_id);

}

void CollectionManager::StopScan() { watcher_->Stop(); }

void CollectionManager::Rescan(const SongList &songs) {

  qLog(Debug) << "Rescan" << songs.size() << "songs";
  if (!songs.isEmpty()) {
    const quint64 request_id = StartScanRequest(tr("Rescan of %n selected song(s) queued…", nullptr, static_cast<int>(songs.count())));
    if (request_id) watcher_->RescanSongsAsync(songs, request_id);
  }
  else {
    Q_EMIT ScanStatusChanged(tr("No collection songs were selected to rescan."), 8000);
  }

}

void CollectionManager::UpdateCollectionFilter() {

  if (!collection_list_->ShowsOneOfSeveral()) {
    model_->filter()->ClearFilterDirectoryIds();
    return;
  }

  model_->filter()->SetFilterDirectoryIds(CollectionList::DirectoryIds(collection_list_->items(), collection_list_->current_id(), model_->directory_model()->directories()));

}

void CollectionManager::SelectCollectionOfDirectory(const int directory_id) {

  if (!collection_list_->ShowsOneOfSeveral()) return;

  const QMap<int, CollectionDirectory> &directories = model_->directory_model()->directories();
  if (!directories.contains(directory_id)) return;

  collection_list_->SetCurrent(CollectionList::IdForPath(collection_list_->items(), directories.value(directory_id).path));

}

void CollectionManager::UpdateWatcherPaused() {

  if (exiting_) return;
  // Signals from different workers may arrive out of order. Snapshot the
  // pause before checking tasks so a new operation always invalidates this
  // resume, even if it finishes before the database processes the request.
  const quint64 pause_id = watcher_->rescan_pause_id();
  if (task_manager_->BlocksCollectionScans()) return;

  // Resume after the organizer's path changes on the database thread.
  QMetaObject::invokeMethod(&*backend_, [backend = backend_.get(), pause_id]() {
    Q_EMIT backend->ResumeCollectionScans(pause_id);
  }, Qt::QueuedConnection);

}

void CollectionManager::ReloadSettings() {

  if (watcher_) {
    watcher_->ReloadSettingsAsync();
  }

  model_->ReloadSettings();
  collection_list_->ReloadSettings();

  Settings s;
  s.beginGroup(CollectionSettings::kSettingsGroup);
  save_playcounts_to_files_ = s.value(CollectionSettings::kSavePlayCounts, CollectionSettings::kDefaultSavePlayCounts).toBool();
  save_ratings_to_files_ = s.value(CollectionSettings::kSaveRatings, CollectionSettings::kDefaultSaveRatings).toBool();
  save_lyrics_to_files_ = s.value(CollectionSettings::kSaveLyrics, CollectionSettings::kDefaultSaveLyrics).toBool();
  s.endGroup();

}

void CollectionManager::CurrentSongChanged(const Song &song) {

  if (exiting_) return;

  current_song_url_ = song.url();

  if (!pending_song_saves_.isEmpty()) {
    SavePendingSongSaves();
  }

}

void CollectionManager::Stopped() {

  if (exiting_) return;

  current_song_url_ = QUrl();

  if (!pending_song_saves_.isEmpty()) {
    SavePendingSongSaves();
  }

}

void CollectionManager::SyncPlaycountAndRatingToFilesAsync() {

  // Exit() waited for the sync, it must not be started again, it uses this object and the backend.
  if (exiting_) return;

  if (sync_playcount_and_rating_future_.isRunning()) {
    // The running sync might have read the songs before they changed, so sync again when it finishes.
    qLog(Debug) << "Already saving playcounts and ratings to the files, saving again when finished";
    sync_playcount_and_rating_pending_ = true;
    return;
  }

  abort_sync_playcount_and_rating_ = false;
  sync_playcount_and_rating_pending_ = false;
  sync_playcount_and_rating_future_ = QtConcurrent::run(&CollectionManager::SyncPlaycountAndRatingToFiles, this);

  QFutureWatcher<void> *watcher = new QFutureWatcher<void>(this);
  QObject::connect(watcher, &QFutureWatcher<void>::finished, this, [this, watcher]() {
    watcher->deleteLater();
    if (sync_playcount_and_rating_pending_ && !abort_sync_playcount_and_rating_) {
      SyncPlaycountAndRatingToFilesAsync();
    }
  });
  watcher->setFuture(sync_playcount_and_rating_future_);

}

void CollectionManager::SyncPlaycountAndRatingToFiles() {

  const int task_id = task_manager_->StartTask(tr("Saving playcounts and ratings"));
  task_manager_->SetTaskBlocksCollectionScans(task_id);

  const SongList songs = backend_->GetAllSongs();
  const quint64 nb_songs = static_cast<quint64>(songs.size());
  SaveTagsOptions save_tags_options;
  save_tags_options.setFlag(SaveTagsOption::Playcount);
  save_tags_options.setFlag(SaveTagsOption::Rating);
  int failures = 0;
  QString first_error;
  quint64 i = 0;
  for (const Song &song : songs) {
    if (abort_sync_playcount_and_rating_) break;
    if (!CanSaveToFile(song)) {
      task_manager_->SetTaskProgress(task_id, ++i, nb_songs);
      continue;
    }
    // Recheck the row under the file lock. The track may have moved or
    // received a newer play count or rating since the sync started.
    const int song_id = song.id();
    const QUrl url = song.url();
    const TaggerResult result = tagger_client_->WriteFileBlocking(url.toLocalFile(), [this, song_id, url](Song &current_song) {
      if (abort_sync_playcount_and_rating_) return false;
      current_song = backend_->GetSongById(song_id);
      return current_song.is_valid() && current_song.url() == url && CanSaveToFile(current_song);
    }, save_tags_options);
    if (!result.success()) {
      ++failures;
      if (failures == 1) first_error = tr("%1 (%2)").arg(url.toLocalFile(), result.error_string());
    }
    task_manager_->SetTaskProgress(task_id, ++i, nb_songs);
  }

  // This is done in a concurrent thread so close the unique DB connection.
  backend_->Close();

  task_manager_->SetTaskFinished(task_id);
  // An offline folder can fail for many songs. Report the manual sync once.
  if (failures && !abort_sync_playcount_and_rating_) {
    Q_EMIT Error(tr("Could not save play counts and ratings for %n file(s). The first error occurred in %1.", nullptr, failures).arg(first_error));
  }

}

CollectionManager::PendingSongSave &CollectionManager::PendingSaveFor(const Song &song) {

  PendingSongSave &pending = pending_song_saves_[song.url()];
  // The same path can be reused for another entry during playback.
  if (pending.song.id() != song.id() || pending.song.url() != song.url()) {
    pending = PendingSongSave();
    pending.song = song;
  }
  return pending;

}

void CollectionManager::SongsPlaycountChanged(const SongList &songs, const bool save_tags) {

  if (save_tags || save_playcounts_to_files_) SaveStatistics(songs, SaveTagsOption::Playcount);

}

void CollectionManager::SongsRatingChanged(const SongList &songs, const bool save_tags) {

  if (save_tags || save_ratings_to_files_) SaveStatistics(songs, SaveTagsOption::Rating);

}

void CollectionManager::SaveStatistics(const SongList &songs, const SaveTagsOption field) {

  for (const Song &song : songs) {
    if (!CanSaveToFile(song)) continue;
    if (IsCurrentSongSaveDeferred(song, current_song_url_)) {
      PendingSongSave &pending = PendingSaveFor(song);
      pending.statistics.setFlag(field);
      if (field == SaveTagsOption::Playcount) pending.song.set_playcount(song.playcount());
      if (field == SaveTagsOption::Rating) pending.song.set_rating(song.rating());
    }
    else {
      SaveStatisticsToFile(song, field);
    }
  }

}

void CollectionManager::SaveStatisticsToFile(const Song &song, const SaveTagsOptions options) {

  const QUrl url = song.url();
  if (song.id() == -1) {
    (void)tagger_client_->WriteFileAsync(url.toLocalFile(), song, options);
    return;
  }

  // Even an immediate save can wait in the tagger queue behind a long write.
  // Refresh the row after acquiring the same file lock used by bulk sync.
  (void)tagger_client_->WriteFileAsync(url.toLocalFile(), [backend = backend_, id = song.id(), url](Song &current) {
    current = backend->GetSongById(id);
    backend->Close();
    return current.is_valid() && current.url() == url && CanSaveToFile(current);
  }, options);

}

void CollectionManager::SaveLyrics(const Song &song, const QString &lyrics, const QString &synced_lyrics) {

  if (!song.is_local_collection_song() || song.id() == -1 || (lyrics.isEmpty() && synced_lyrics.isEmpty())) return;

  // Always save to the database first, the storage type is changed to the tags once they have been written successfully.
  // Only if the song still has no lyrics, they could have been added while searching.
  if (!lyrics.isEmpty()) {
    backend_->UpdateSongLyricsAsync(song.id(), false, lyrics, Song::StorageType::Database, true, save_lyrics_to_files_);
  }
  if (!synced_lyrics.isEmpty()) {
    backend_->UpdateSongLyricsAsync(song.id(), true, synced_lyrics, Song::StorageType::Database, true, save_lyrics_to_files_);
  }

}

void CollectionManager::SongsLyricsChanged(const SongList &songs, const bool save_lyrics_tags, const bool save_synced_lyrics_tags) {

  if (!save_lyrics_tags && !save_synced_lyrics_tags) return;

  // Lyrics changed after the backend started exiting are kept in the database, the storage type can't be updated when they're saved to the tags.
  if (backend_exiting_) {
    qLog(Debug) << "Not saving lyrics to the tags while exiting, they're kept in the collection";
    return;
  }

  for (const Song &song : songs) {

    // CUE tracks share one media file, so their lyrics are kept in the database, the tags would be for all tracks.
    if (!CanSaveToFile(song)) continue;

    // Only the requested kind of lyrics should be copied from the database.
    for (const bool synced : {false, true}) {
      if (synced ? !save_synced_lyrics_tags : !save_lyrics_tags) continue;
      if (synced ? !song.synced_lyrics_supported() : !song.lyrics_supported()) continue;
      if ((synced ? song.synced_lyrics_storage_type() : song.lyrics_storage_type()) != Song::StorageType::Database) continue;
      const QString lyrics = synced ? song.synced_lyrics() : song.lyrics();
      if (lyrics.isEmpty()) continue;

      if (IsCurrentSongSaveDeferred(song, current_song_url_)) {
        PendingSongSave &pending = PendingSaveFor(song);
        if (synced) pending.synced_lyrics = lyrics;
        else pending.lyrics = lyrics;
      }
      else {
        SaveLyricsToFile(song, lyrics, synced);
      }
    }
  }

}

void CollectionManager::SaveLyricsToFile(const Song &song, const QString &lyrics, const bool synced) {

  const QUrl url = song.url();
  const int id = song.id();
  // A move, rescan or lyric edit can happen during playback or while this
  // request is queued. Check the exact field to be written under the file lock.
  const auto can_save = [backend = backend_, id, url, lyrics, synced]() {
    const Song current = backend->GetSongById(id);
    backend->Close();
    if (!current.is_valid() || current.url() != url || !CanSaveToFile(current)) return false;
    if (synced) {
      return current.synced_lyrics_supported() && current.synced_lyrics_storage_type() == Song::StorageType::Database && current.synced_lyrics() == lyrics;
    }
    return current.lyrics_supported() && current.lyrics_storage_type() == Song::StorageType::Database && current.lyrics() == lyrics;
  };

  ++lyrics_saves_running_;
  const TaggerReplyPtr reply = tagger_client_->SaveSongLyricsAsync(url.toLocalFile(), lyrics, synced, can_save);
  QObject::connect(&*reply, &TaggerReply::Finished, this, [this, id, url, lyrics, synced](const QString &filename, const TaggerResult &result) {
    if (result.success()) {
      backend_->UpdateSongLyricsStorageTypeAsync(id, url, synced, lyrics, Song::StorageType::Database, Song::StorageType::Tag);
    }
    else if (result.error_code != TaggerResult::ErrorCode::Skipped) {
      qLog(Error) << "Could not save lyrics to" << filename << result.error_string();
    }
    LyricsSaveFinished();
  });

}

bool CollectionManager::CanSaveToFile(const Song &song) {

  // CUE tracks share one media file, so their playcounts, ratings and lyrics are only kept in the database, the tags would be for all tracks of the file.
  return song.url().isLocalFile() && !song.unavailable() && !song.has_cue();

}

bool CollectionManager::IsCurrentSongSaveDeferred(const Song &song, const QUrl &current_song_url) {

  // Writing to these file types while they are playing can interrupt playback, so the save is deferred until the song is no longer playing.
  return song.url().isLocalFile() && song.url() == current_song_url && (song.filetype() == Song::FileType::OggFlac || song.filetype() == Song::FileType::OggVorbis || song.filetype() == Song::FileType::OggOpus || song.filetype() == Song::FileType::MPEG);

}

void CollectionManager::SavePendingSongSaves() {

  for (auto it = pending_song_saves_.begin(); it != pending_song_saves_.end();) {
    if (it.key() == current_song_url_) {
      ++it;
      continue;
    }
    const PendingSongSave &pending = it.value();
    if (pending.statistics) SaveStatisticsToFile(pending.song, pending.statistics);
    if (!pending.lyrics.isEmpty()) SaveLyricsToFile(pending.song, pending.lyrics, false);
    if (!pending.synced_lyrics.isEmpty()) SaveLyricsToFile(pending.song, pending.synced_lyrics, true);
    it = pending_song_saves_.erase(it);
  }

}
