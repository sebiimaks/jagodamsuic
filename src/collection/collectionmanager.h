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

#ifndef COLLECTIONMANAGER_H
#define COLLECTIONMANAGER_H

#include "config.h"

#include <atomic>

#include <QObject>
#include <QFuture>
#include <QList>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QString>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "tagger/savetagsoptions.h"

class QThread;
class Thread;
class Database;
class TaskManager;
class TaggerClient;
class CollectionBackend;
class CollectionModel;
class CollectionWatcher;
class CollectionList;
class AlbumCoverLoader;

class CollectionManager : public QObject {
  Q_OBJECT

 public:
  explicit CollectionManager(const SharedPtr<Database> database,
                             const SharedPtr<TaskManager> task_manager,
                             const SharedPtr<TaggerClient> tagger_client,
                             const SharedPtr<AlbumCoverLoader> albumcover_loader,
                             QObject *parent = nullptr);

  ~CollectionManager() override;

  static const char *kSongsTable;
  static const char *kFtsTable;
  static const char *kDirsTable;
  static const char *kSubdirsTable;

  void Init();
  void Exit();

  SharedPtr<CollectionBackend> backend() const { return backend_; }
  CollectionWatcher *watcher() const { return watcher_; }
  const QString &scan_access_message() const { return scan_access_message_; }
  CollectionModel *model() const { return model_; }
  // The collections, like music and audiobooks, and the one shown in the collection view.
  CollectionList *collection_list() const { return collection_list_; }

  // Shows the collection of the directory, when one of several collections is shown, like when showing a song in the collection.
  void SelectCollectionOfDirectory(const int directory_id);

  QString full_rescan_reason(const int schema_version) const { return full_rescan_revisions_.value(schema_version, QString()); }

  void SyncPlaycountAndRatingToFilesAsync();

 private:
  struct PendingSongSave {
    Song song;
    SaveTagsOptions statistics;
    QString lyrics;
    QString synced_lyrics;
  };

  void SyncPlaycountAndRatingToFiles();
  PendingSongSave &PendingSaveFor(const Song &song);
  void SavePendingSongSaves();
  void SaveStatistics(const SongList &songs, SaveTagsOption field);
  void SaveStatisticsToFile(const Song &song, SaveTagsOptions options);
  void SaveLyricsToFile(const Song &song, const QString &lyrics, bool synced);
  void LyricsSaveFinished();
  void SavePendingSongSavesAndExit();
  void BackendChangesReceived();
  void ExitBackendAndWatcher();
  void CheckExitFinished();
  static bool IsCurrentSongSaveDeferred(const Song &song, const QUrl &current_song_url);
  static bool CanSaveToFile(const Song &song);
  quint64 StartScanRequest(const QString &message);
  void ManualScanStarted(const quint64 request_id);
  void ManualScanFinished(quint64 request_id, const QString &message);

 public Q_SLOTS:
  void ReloadSettings();

  void UpdateWatcherPaused();

  void FullScan();
  void StopScan();
  void Rescan(const SongList &songs);

  void IncrementalScan();

  void CurrentSongChanged(const Song &song);
  void Stopped();

  // Saves lyrics found automatically for a collection song, to the tags if enabled in the settings, otherwise to the database only.
  void SaveLyrics(const Song &song, const QString &lyrics, const QString &synced_lyrics);

 private Q_SLOTS:
  void ExitReceived();
  // Shows only the songs of the directories of the shown collection, or all songs when all or the only collection is shown.
  void UpdateCollectionFilter();
  void SongsPlaycountChanged(const SongList &songs, const bool save_tags = false);
  void SongsRatingChanged(const SongList &songs, const bool save_tags = false);
  void SongsLyricsChanged(const SongList &songs, const bool save_lyrics_tags, const bool save_synced_lyrics_tags);

 Q_SIGNALS:
  void Error(const QString &error);
  void ExitFinished();
  void ScanStatusChanged(const QString &message, int timeout_ms);
  void ScanAccessChanged(const QString &message);

 private:
  const SharedPtr<TaskManager> task_manager_;
  const SharedPtr<TaggerClient> tagger_client_;

  SharedPtr<CollectionBackend> backend_;
  CollectionModel *model_;
  CollectionList *collection_list_;

  CollectionWatcher *watcher_;
  Thread *watcher_thread_;
  QThread *original_thread_;

  quint64 next_scan_request_id_ = 1;
  QSet<quint64> pending_scans_;
  QSet<quint64> running_scans_;
  QString scan_access_message_;

  // DB schema versions which should trigger a full collection rescan (each of those with a short reason why).
  QHash<int, QString> full_rescan_revisions_;

  QList<QObject*> wait_for_exit_;

  bool save_playcounts_to_files_;
  bool save_ratings_to_files_;
  bool save_lyrics_to_files_;

  QUrl current_song_url_;

  QMap<QUrl, PendingSongSave> pending_song_saves_;

  // The sync runs in a concurrent thread using this object, so it is aborted and waited for when exiting.
  QFuture<void> sync_playcount_and_rating_future_;
  std::atomic<bool> abort_sync_playcount_and_rating_;
  // A sync was requested while one was running, which might have read the songs before they changed.
  bool sync_playcount_and_rating_pending_;

  // Lyrics being saved to the files, the storage type is updated in the backend when they are saved, so the backend exits after them.
  int lyrics_saves_running_;
  bool exiting_;
  bool exit_backend_after_lyrics_saves_;
  bool backend_exiting_;
};

#endif
