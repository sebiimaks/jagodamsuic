/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include "gtest_include.h"

#include <functional>
#include <thread>

#include <QCoreApplication>
#include <QByteArray>
#include <QObject>
#include <QEvent>
#include <QThread>
#include <QEventLoop>
#include <QTimer>
#include <QUrl>
#include <QString>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QTemporaryDir>
#include <QFileInfo>
#include <QDateTime>
#include <QThreadPool>
#include <QSet>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/database.h"
#include "core/taskmanager.h"
#include "tagger/taggerclient.h"
#include "tagger/taggertaglib.h"
#include "covermanager/albumcoverloader.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionwatcher.h"
#include "collection/collectionmodel.h"
#include "collection/collectionfilter.h"
#include "collection/collectionlist.h"
#include "collection/collectiondirectory.h"
#include "collection/collectiondirectorymodel.h"
#include "core/settings.h"
#include "constants/collectionsettings.h"

#include "test_utils.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

class CollectionManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {

    // A database file, not an in-memory database, since the lyrics are checked against the collection in another thread, which has its own connection.
    ASSERT_TRUE(temp_dir_.isValid());
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    task_manager_ = make_shared<TaskManager>();

    // The tagger runs in its own thread like in the application, and is deleted after the thread is stopped.
    tagger_client_thread_ = new QThread();
    TaggerClient *tagger_client = new TaggerClient();
    tagger_client->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
    tagger_client_ = SharedPtr<TaggerClient>(tagger_client, [](TaggerClient *client) { Q_UNUSED(client) });
    tagger_client_raw_ = tagger_client;

    albumcover_loader_ = make_shared<AlbumCoverLoader>(tagger_client_);
    collection_manager_ = new CollectionManager(database_, task_manager_, tagger_client_, albumcover_loader_);
    collection_manager_->Init();

  }

  void TearDown() override {

    delete collection_manager_;
    // The collection model loads the songs in the global thread pool, the load keeps the backend and the database, and could otherwise still run after the QCoreApplication was destroyed when the process exits.
    QThreadPool::globalInstance()->waitForDone();
    // The collection watcher is deleted later, and keeps the backend and the database, so delete it before the database is closed.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    albumcover_loader_.reset();
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_raw_;
    delete tagger_client_thread_;
    tagger_client_.reset();
    database_->Close();
    database_.reset();

  }

  // Exits the collection and then the tagger, in the same order as the application.
  bool Exit() {

    if (!WaitForSignal([this]() { collection_manager_->Exit(); }, collection_manager_, &CollectionManager::ExitFinished)) return false;
    return WaitForSignal([this]() { tagger_client_->ExitAsync(); }, tagger_client_raw_, &TaggerClient::ExitFinished);

  }

  template<typename Sender, typename Signal>
  static bool WaitForSignal(const std::function<void()> &start, Sender *sender, Signal signal) {

    QEventLoop loop;
    bool received = false;
    QObject::connect(sender, signal, &loop, [&loop, &received]() {
      received = true;
      loop.quit();
    });
    QTimer::singleShot(10000, &loop, &QEventLoop::quit);
    start();
    if (!received) loop.exec();
    return received;

  }

  QTemporaryDir temp_dir_;
  SharedPtr<Database> database_;
  SharedPtr<TaskManager> task_manager_;
  QThread *tagger_client_thread_ = nullptr;
  TaggerClient *tagger_client_raw_ = nullptr;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
  CollectionManager *collection_manager_ = nullptr;

  // Returns if the collection watcher's rescan is paused, after the calls queued to the collection watcher's thread before it.
  bool WatcherRescanPaused() const {

    CollectionWatcher *watcher = collection_manager_->watcher();
    bool paused = false;
    QMetaObject::invokeMethod(watcher, [watcher, &paused]() { paused = watcher->rescan_paused(); }, Qt::BlockingQueuedConnection);
    return paused;

  }

  // Use an empty watched directory so scans cannot modify these test rows.
  void AddTestMp3(const QString &name, Song &song) {
    const QString filename = temp_dir_.filePath(name);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
    song = Song(Song::Source::Collection);
    song.set_url(QUrl::fromLocalFile(filename));
    song.set_filetype(Song::FileType::MPEG);
    song.set_directory_id(1);
    song.set_title(name);
    song.set_artist(u"Test artist"_s);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    collection_manager_->backend()->AddOrUpdateSongs({song});
    const SongList songs = collection_manager_->backend()->GetSongsByUrl(song.url());
    ASSERT_EQ(1, songs.count());
    song = songs.first();
  }

  void QueueTagSaves(const Song &song) {
    const auto backend = collection_manager_->backend();
    backend->UpdatePlayCount(song.artist(), song.title(), 7, true);
    backend->UpdateSongRating(song.id(), 0.8F, true);
    backend->UpdateSongLyrics(song.id(), false, u"Lyrics"_s, static_cast<int>(Song::StorageType::Database), false, true);
    backend->UpdateSongLyrics(song.id(), true, u"[00:01.00]Lyrics"_s, static_cast<int>(Song::StorageType::Database), false, true);
  }

  void CheckSkippedTagSaves(const Song &original) const {
    QFile sample(u":/audio/strawberry.mp3"_s);
    QFile file(original.url().toLocalFile());
    ASSERT_TRUE(sample.open(QIODevice::ReadOnly));
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_EQ(sample.readAll(), file.readAll());
    const Song current = collection_manager_->backend()->GetSongById(original.id());
    EXPECT_EQ(7U, current.playcount());
    EXPECT_FLOAT_EQ(0.8F, current.rating());
    EXPECT_EQ(u"Lyrics"_s, current.lyrics());
    EXPECT_EQ(u"[00:01.00]Lyrics"_s, current.synced_lyrics());
    EXPECT_EQ(Song::StorageType::Database, current.lyrics_storage_type());
    EXPECT_EQ(Song::StorageType::Database, current.synced_lyrics_storage_type());
  }
};

TEST_F(CollectionManagerTest, ManualScansAcknowledgeQueuedAndEmptyCollectionResults) {

  QSignalSpy status(collection_manager_, &CollectionManager::ScanStatusChanged);
  collection_manager_->FullScan();
  collection_manager_->IncrementalScan();
  ASSERT_EQ(2, status.count());
  EXPECT_EQ(0, status.at(0).at(1).toInt());
  EXPECT_EQ(0, status.at(1).at(1).toInt());
  // Each request says when it starts, then when it's done, in that order, the first one also says that the second one is waiting.
  ASSERT_TRUE(QTest::qWaitFor([&status]() { return status.count() == 6; }, 5000));
  EXPECT_EQ(0, status.at(2).at(1).toInt());
  EXPECT_TRUE(status.at(2).first().toString().contains(u"1 more"_s));
  EXPECT_EQ(0, status.at(3).at(1).toInt());
  EXPECT_FALSE(status.at(3).first().toString().isEmpty());
  EXPECT_EQ(0, status.at(4).at(1).toInt());
  EXPECT_TRUE(status.at(4).first().toString().isEmpty());
  EXPECT_GT(status.at(5).at(1).toInt(), 0);
  EXPECT_FALSE(status.last().first().toString().isEmpty());

  status.clear();
  collection_manager_->Rescan(SongList());
  ASSERT_EQ(1, status.count());
  EXPECT_GT(status.first().at(1).toInt(), 0);
  EXPECT_TRUE(status.first().first().toString().contains(u"selected"_s));

}

TEST_F(CollectionManagerTest, DeferredFullScanAcknowledgesBothRequestsAfterPendingDatabaseWork) {

  const int task = task_manager_->StartTask(u"Moving files"_s);
  task_manager_->SetTaskBlocksCollectionScans(task);
  ASSERT_TRUE(WatcherRescanPaused());
  QSignalSpy status(collection_manager_, &CollectionManager::ScanStatusChanged);
  collection_manager_->IncrementalScan();
  collection_manager_->FullScan();
  ASSERT_TRUE(WatcherRescanPaused());  // Wait for both queued requests.
  ASSERT_EQ(2, status.count());

  // Simulate the last file move waiting in the backend's event queue.
  bool stored = false;
  QMetaObject::invokeMethod(&*collection_manager_->backend(), [&stored]() { stored = true; }, Qt::QueuedConnection);
  task_manager_->SetTaskFinished(task);
  EXPECT_TRUE(WatcherRescanPaused());
  ASSERT_TRUE(QTest::qWaitFor([&status]() { return status.count() == 6; }, 5000));
  EXPECT_TRUE(stored);
  EXPECT_TRUE(status.at(3).first().toString().isEmpty());
  EXPECT_GT(status.last().at(1).toInt(), 0);
  EXPECT_FALSE(WatcherRescanPaused());

}

TEST_F(CollectionManagerTest, EarlierResumeWaitsForTheLastOperationsDatabaseChanges) {

  CollectionBackend *backend = collection_manager_->backend().get();
  ASSERT_EQ(QThread::currentThread(), backend->thread());
  for (const bool from_worker : {false, true}) {
    SCOPED_TRACE(from_worker);
    const int first = task_manager_->StartTask(u"First move"_s);
    task_manager_->SetTaskBlocksCollectionScans(first);
    QSignalSpy status(collection_manager_, &CollectionManager::ScanStatusChanged);
    collection_manager_->FullScan();
    ASSERT_TRUE(WatcherRescanPaused());
    task_manager_->SetTaskFinished(first);

    // Complete a second operation before the database processes the first
    // resume. A worker may finish before the main thread sees its signals.
    bool stored = false;
    const auto move = [this, backend, &stored]() {
      const int second = task_manager_->StartTask(u"Second move"_s);
      task_manager_->SetTaskBlocksCollectionScans(second);
      QMetaObject::invokeMethod(backend, [this, &stored]() {
        // The first resume has reached the watcher, but this path change
        // still needs to be applied before the deferred scan can start.
        EXPECT_TRUE(WatcherRescanPaused());
        stored = true;
      }, Qt::QueuedConnection);
      task_manager_->SetTaskFinished(second);
    };
    if (from_worker) std::thread(move).join();
    else move();

    QCoreApplication::sendPostedEvents(backend, QEvent::MetaCall);
    ASSERT_TRUE(stored);
    ASSERT_TRUE(QTest::qWaitFor([&status]() { return status.count() == 3; }, 5000));
    EXPECT_GT(status.last().at(1).toInt(), 0);
    EXPECT_FALSE(WatcherRescanPaused());
  }

}

TEST_F(CollectionManagerTest, RetainsStartupAccessWarningUntilTheFolderReturns) {

  QTemporaryDir scan_dir(QDir::currentPath() + u"/collection-manager-access-XXXXXX"_s);
  ASSERT_TRUE(scan_dir.isValid());
  const QString directory = scan_dir.filePath(u"unmounted-music"_s);
  QSignalSpy access(collection_manager_, &CollectionManager::ScanAccessChanged);
  collection_manager_->backend()->AddDirectory(directory);
  ASSERT_TRUE(QTest::qWaitFor([&access]() { return !access.isEmpty(); }, 5000));
  // A main window connecting after this scan must still see the warning.
  EXPECT_TRUE(collection_manager_->scan_access_message().contains(u"unmounted-music"_s));
  EXPECT_EQ(access.last().first().toString(), collection_manager_->scan_access_message());

  ASSERT_TRUE(QDir().mkpath(directory));
  collection_manager_->IncrementalScan();
  ASSERT_TRUE(QTest::qWaitFor([this]() { return collection_manager_->scan_access_message().isEmpty(); }, 5000));
  EXPECT_TRUE(access.last().first().toString().isEmpty());
  ASSERT_TRUE(Exit());

}

TEST_F(CollectionManagerTest, FullRescanReportsCompletionAfterChangedFlacTagsAreStored) {

  Settings settings;
  settings.beginGroup(CollectionSettings::kSettingsGroup);
  const QVariant old_monitor = settings.value(CollectionSettings::kMonitor);
  settings.setValue(CollectionSettings::kMonitor, false);
  const auto restore_settings = qScopeGuard([&settings, old_monitor]() {
    if (old_monitor.isValid()) settings.setValue(CollectionSettings::kMonitor, old_monitor);
    else settings.remove(CollectionSettings::kMonitor);
  });
  collection_manager_->ReloadSettings();

  // Collection scanning rejects tmpfs, which can back the system temporary directory on Linux.
  QTemporaryDir scan_dir(QDir::currentPath() + u"/collection-manager-rescan-XXXXXX"_s);
  ASSERT_TRUE(scan_dir.isValid());
  const QString directory = scan_dir.filePath(u"collection"_s);
  const QString filename = directory + u"/external-tags.flac"_s;
  ASSERT_TRUE(QDir().mkpath(directory));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
  const QUrl url = QUrl::fromLocalFile(filename);
  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  backend->AddDirectory(directory);
  ASSERT_TRUE(QTest::qWaitFor([&backend, &url]() { return !backend->GetSongsByUrl(url).isEmpty(); }, 5000));
  // Wait until the watcher finished the initial scan before simulating the external editor.
  WatcherRescanPaused();
  Song changed = backend->GetSongsByUrl(url).first();
  const int id = changed.id();
  changed.set_title(u"External title"_s);
  changed.set_artist(u"External artist"_s);
  changed.set_album(u"External album"_s);
  changed.set_albumartist(u"External album artist"_s);
  changed.set_track(7);
  ASSERT_TRUE(tagger_client_->WriteFileBlocking(filename, changed).success());
  EXPECT_NE(changed.title(), backend->GetSongsByUrl(url).first().title());

  QSignalSpy status(collection_manager_, &CollectionManager::ScanStatusChanged);
  bool persisted_before_completion = false;
  const QMetaObject::Connection connection = QObject::connect(collection_manager_, &CollectionManager::ScanStatusChanged,
                                                             collection_manager_, [&backend, &url, &persisted_before_completion](const QString &, const int timeout_ms) {
    if (timeout_ms == 0) return;
    const SongList songs = backend->GetSongsByUrl(url);
    persisted_before_completion = songs.count() == 1 && songs.first().title() == u"External title"_s;
  });
  const auto disconnect = qScopeGuard([connection]() { QObject::disconnect(connection); });
  collection_manager_->FullScan();
  ASSERT_EQ(1, status.count());
  // The completion is the status with a timeout, the scan says when it starts before it.
  ASSERT_TRUE(QTest::qWaitFor([&status]() { return !status.isEmpty() && status.last().at(1).toInt() > 0; }, 5000));
  EXPECT_TRUE(persisted_before_completion);
  const Song saved = backend->GetSongsByUrl(url).first();
  EXPECT_EQ(id, saved.id());
  EXPECT_EQ(changed.title(), saved.title());
  EXPECT_EQ(changed.artist(), saved.artist());
  EXPECT_EQ(changed.album(), saved.album());
  EXPECT_EQ(changed.albumartist(), saved.albumartist());
  EXPECT_EQ(7, saved.track());
  CollectionModel *model = collection_manager_->model();
  ASSERT_TRUE(QTest::qWaitFor([model, id]() {
    const QModelIndex index = model->IndexOfSong(id);
    return index.isValid() && index.data(Qt::DisplayRole).toString().contains(u"External title"_s);
  }, 5000));

}

TEST_F(CollectionManagerTest, ExitSavesDeferredPlaycountAndRating) {

  TemporaryResource r(u":/audio/strawberry.mp3"_s);

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(r.fileName()));
  song.set_filetype(Song::FileType::MPEG);
  song.set_playcount(7);
  song.set_rating(0.8F);

  // Saving the playcount and rating of the playing MP3 file is deferred until the song is no longer playing, playback is not stopped when exiting.
  collection_manager_->CurrentSongChanged(song);
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsPlaycountChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsRatingChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(r.fileName(), &saved_song).success());
  EXPECT_EQ(7U, saved_song.playcount());
  EXPECT_FLOAT_EQ(0.8F, saved_song.rating());

}

TEST_F(CollectionManagerTest, ExitSavesDeferredLyrics) {

  // The song is added to the collection directly, its directory is an empty collection directory, so the collection watcher doesn't find any songs when it scans it.
  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString filename = temp_dir_.filePath(u"01.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_filetype(Song::FileType::MPEG);
  song.set_directory_id(1);
  song.set_title(u"Title"_s);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  backend->AddOrUpdateSongs(SongList() << song);
  const SongList songs = backend->GetSongsByUrl(song.url());
  ASSERT_EQ(1, songs.count());
  song = songs.first();

  // Saving the lyrics of the playing MP3 file is deferred until the song is no longer playing, playback is not stopped when exiting.
  collection_manager_->CurrentSongChanged(song);
  ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::DirectConnection, Q_ARG(int, song.id()), Q_ARG(bool, false), Q_ARG(QString, u"Deferred lyrics"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, &saved_song).success());
  EXPECT_EQ(u"Deferred lyrics"_s, saved_song.lyrics());

}

TEST_F(CollectionManagerTest, DeferredStatisticsUseLatestCollectionValuesOnExit) {

  const auto backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  Song song;
  ASSERT_NO_FATAL_FAILURE(AddTestMp3(u"playing.mp3"_s, song));
  collection_manager_->CurrentSongChanged(song);
  song.set_playcount(12);
  song.set_rating(0.2F);
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsPlaycountChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsRatingChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));

  // The collection has newer values before the pending write gets the file lock.
  backend->IncrementPlayCount(song.id());
  backend->UpdateSongRating(song.id(), 0.8F);
  const Song current = backend->GetSongById(song.id());
  ASSERT_NE(song.playcount(), current.playcount());
  ASSERT_NE(song.rating(), current.rating());
  ASSERT_TRUE(Exit());
  Song saved;
  ASSERT_TRUE(TaggerTagLib().ReadFile(song.url().toLocalFile(), &saved).success());
  EXPECT_EQ(current.playcount(), saved.playcount());
  EXPECT_FLOAT_EQ(current.rating(), saved.rating());

}

TEST_F(CollectionManagerTest, DeferredTagsSkipMovedFilesAndNewCueTracks) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  SongList originals;
  for (const bool moved : {true, false}) {
    Song original;
    ASSERT_NO_FATAL_FAILURE(AddTestMp3(moved ? u"original.mp3"_s : u"shared.mp3"_s, original));
    originals << original;
    collection_manager_->CurrentSongChanged(original);
    QueueTagSaves(original);
    if (moved) {
      // Another file now occupies the old location.
      const QString destination = temp_dir_.filePath(u"moved.mp3"_s);
      ASSERT_TRUE(QFile::copy(original.url().toLocalFile(), destination));
      backend->SongPathChanged(original, QFileInfo(destination), {});
      ASSERT_EQ(QUrl::fromLocalFile(destination), backend->GetSongById(original.id()).url());
    }
    else {
      Song track = backend->GetSongById(original.id());
      track.set_cue_path(temp_dir_.filePath(u"shared.cue"_s));
      backend->AddOrUpdateSongs({track});
      ASSERT_TRUE(backend->GetSongById(original.id()).has_cue());
    }
  }

  ASSERT_TRUE(Exit());
  for (const Song &original : originals) {
    CheckSkippedTagSaves(original);
  }

}

TEST_F(CollectionManagerTest, SyncAndDeferredSavesSkipUnavailableSongs) {

  const auto backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  Song song;
  ASSERT_NO_FATAL_FAILURE(AddTestMp3(u"unavailable.mp3"_s, song));
  collection_manager_->CurrentSongChanged(song);
  QueueTagSaves(song);

  // A new file can occupy the missing song's path before another scan.
  backend->MarkSongsUnavailable({song});
  ASSERT_TRUE(backend->GetSongById(song.id()).unavailable());
  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  CheckSkippedTagSaves(song);
  ASSERT_TRUE(Exit());
  CheckSkippedTagSaves(song);

}

TEST_F(CollectionManagerTest, QueuedTagSavesRecheckTheSongAndLyricsWhenTheTaggerIsReady) {

  const auto backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  Song moved;
  Song unavailable;
  Song edited;
  ASSERT_NO_FATAL_FAILURE(AddTestMp3(u"original.mp3"_s, moved));
  ASSERT_NO_FATAL_FAILURE(AddTestMp3(u"unavailable.mp3"_s, unavailable));
  ASSERT_NO_FATAL_FAILURE(AddTestMp3(u"edited.mp3"_s, edited));
  Song original;
  ASSERT_TRUE(TaggerTagLib().ReadFile(edited.url().toLocalFile(), &original).success());

  // No playback deferral. Hold the tagger until the database changes have
  // overtaken the queued requests, including both kinds of lyrics.
  {
    const auto paused = make_shared<QSemaphore>();
    const auto resume = make_shared<QSemaphore>();
    const auto release = qScopeGuard([resume]() { resume->release(); });
    ASSERT_TRUE(QMetaObject::invokeMethod(tagger_client_raw_, [paused, resume]() {
      paused->release();
      EXPECT_TRUE(resume->tryAcquire(1, 10000));
    }, Qt::QueuedConnection));
    ASSERT_TRUE(paused->tryAcquire(1, 10000));
    QueueTagSaves(moved);
    QueueTagSaves(unavailable);
    QueueTagSaves(edited);
    const QString destination = temp_dir_.filePath(u"moved.mp3"_s);
    ASSERT_TRUE(QFile::copy(moved.url().toLocalFile(), destination));
    backend->SongPathChanged(moved, QFileInfo(destination), {});
    ASSERT_EQ(QUrl::fromLocalFile(destination), backend->GetSongById(moved.id()).url());
    backend->MarkSongsUnavailable({unavailable});
    ASSERT_TRUE(backend->GetSongById(unavailable.id()).unavailable());
    backend->UpdateSongLyrics(edited.id(), false, u"Updated"_s, static_cast<int>(Song::StorageType::Database), false, false);
    backend->UpdateSongLyrics(edited.id(), true, u"[00:02.00]Updated"_s, static_cast<int>(Song::StorageType::Database), false, false);
  }

  ASSERT_TRUE(Exit());
  CheckSkippedTagSaves(moved);
  CheckSkippedTagSaves(unavailable);
  // Only the statistics are still eligible for writing to the edited file.
  Song saved;
  ASSERT_TRUE(TaggerTagLib().ReadFile(edited.url().toLocalFile(), &saved).success());
  EXPECT_EQ(7U, saved.playcount());
  EXPECT_FLOAT_EQ(0.8F, saved.rating());
  EXPECT_EQ(original.lyrics(), saved.lyrics());
  EXPECT_EQ(original.synced_lyrics(), saved.synced_lyrics());
  const Song current = backend->GetSongById(edited.id());
  EXPECT_EQ(u"Updated"_s, current.lyrics());
  EXPECT_EQ(u"[00:02.00]Updated"_s, current.synced_lyrics());
  EXPECT_EQ(Song::StorageType::Database, current.lyrics_storage_type());
  EXPECT_EQ(Song::StorageType::Database, current.synced_lyrics_storage_type());

}

// A queued lyric edit must reach the tags and update its storage type before the database exits.
TEST_F(CollectionManagerTest, LyricsSavedWhileExitingAreStoredInTags) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  Song song;
  ASSERT_NO_FATAL_FAILURE(AddTestMp3(u"01.mp3"_s, song));

  // The lyrics are changed in the backend's thread right before exiting, the collection waits for the backend's signal for them, and saves them before the backend exits.
  ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::QueuedConnection, Q_ARG(int, song.id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));
  ASSERT_TRUE(WaitForSignal([this]() { collection_manager_->Exit(); }, collection_manager_, &CollectionManager::ExitFinished));

  // Checked before anything else runs, the database is closed when the collection finished exiting.
  const Song saved_song = backend->GetSongById(song.id());
  EXPECT_EQ(u"Lyrics"_s, saved_song.lyrics());
  EXPECT_EQ(Song::StorageType::Tag, saved_song.lyrics_storage_type());

  ASSERT_TRUE(WaitForSignal([this]() { tagger_client_->ExitAsync(); }, tagger_client_raw_, &TaggerClient::ExitFinished));
  Song song_in_file;
  ASSERT_TRUE(TaggerTagLib().ReadFile(song.url().toLocalFile(), &song_in_file).success());
  EXPECT_EQ(u"Lyrics"_s, song_in_file.lyrics());

}

// Playback continuing during shutdown must not defer a lyric write past backend exit.
TEST_F(CollectionManagerTest, LyricsOfSongPlayedWhileExitingAreNotSavedAfterExit) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  SongList songs;
  for (const QString &name : {u"01.mp3"_s, u"02.mp3"_s}) {
    Song song;
    ASSERT_NO_FATAL_FAILURE(AddTestMp3(name, song));
    songs << song;
  }

  QSignalSpy exited(collection_manager_, &CollectionManager::ExitFinished);

  // The lyrics of the first song are being saved when the collection exits, the second song starts playing, and its lyrics are changed after the collection received the changes of the backend.
  ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::QueuedConnection, Q_ARG(int, songs[0].id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics 1"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));
  ASSERT_TRUE(WaitForSignal([this, backend, &songs]() {
    collection_manager_->Exit();
    collection_manager_->CurrentSongChanged(songs[1]);
    QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::QueuedConnection, Q_ARG(int, songs[1].id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics 2"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true));
  }, collection_manager_, &CollectionManager::ExitFinished));
  const Song song_at_exit = backend->GetSongById(songs[1].id());

  // The song stops after the collection exited, the tagger exits after that, when the saves started by stopping are sent to it.
  collection_manager_->Stopped();
  QThreadPool::globalInstance()->waitForDone();
  QCoreApplication::processEvents();
  QCoreApplication::processEvents();
  ASSERT_TRUE(WaitForSignal([this]() { tagger_client_->ExitAsync(); }, tagger_client_raw_, &TaggerClient::ExitFinished));
  QCoreApplication::processEvents();

  EXPECT_EQ(1, exited.count());

  // The lyrics are in the tags only if they were saved before the collection exited.
  Song song_in_file;
  ASSERT_TRUE(TaggerTagLib().ReadFile(songs[1].url().toLocalFile(), &song_in_file).success());
  EXPECT_EQ(u"Lyrics 2"_s, song_at_exit.lyrics());
  if (song_at_exit.lyrics_storage_type() == Song::StorageType::Tag) {
    EXPECT_EQ(u"Lyrics 2"_s, song_in_file.lyrics());
  }
  else {
    EXPECT_TRUE(song_in_file.lyrics().isEmpty());
  }

}

// Returns a CUE track of the file, CUE tracks share one media file.
Song CueTrack(const QString &filename, const int track) {

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_filetype(Song::FileType::MPEG);
  song.set_cue_path(QFileInfo(filename).absolutePath() + u"/album.cue"_s);
  song.set_track(track);
  song.set_beginning_nanosec((track - 1) * 1000000000LL);
  song.set_playcount(7);
  song.set_rating(0.8F);
  return song;

}

// Regression test: the playcount and rating of a CUE track were saved to the media file, which is shared by all the tracks of the CUE sheet.
TEST_F(CollectionManagerTest, PlaycountAndRatingOfCueTrackAreNotSavedToFile) {

  TemporaryResource r(u":/audio/strawberry.mp3"_s);
  const Song song = CueTrack(r.fileName(), 2);

  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsPlaycountChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsRatingChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(r.fileName(), &saved_song).success());
  EXPECT_EQ(0U, saved_song.playcount());
  EXPECT_FLOAT_EQ(-1.0F, saved_song.rating());

}

// The save of the playing CUE track is not deferred either, it's not saved.
TEST_F(CollectionManagerTest, DeferredPlaycountAndRatingOfCueTrackAreNotSavedToFile) {

  TemporaryResource r(u":/audio/strawberry.mp3"_s);
  const Song song = CueTrack(r.fileName(), 2);

  collection_manager_->CurrentSongChanged(song);
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsPlaycountChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsRatingChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(r.fileName(), &saved_song).success());
  EXPECT_EQ(0U, saved_song.playcount());
  EXPECT_FLOAT_EQ(-1.0F, saved_song.rating());

}

// Regression test: saving the playcounts and ratings of all songs to the files saved them for the CUE tracks to the shared media file, the last track in the collection overwrote the others.
TEST_F(CollectionManagerTest, SyncDoesNotSaveCueTracksToFile) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString cue_filename = temp_dir_.filePath(u"album.mp3"_s);
  const QString filename = temp_dir_.filePath(u"song.mp3"_s);
  for (const QString &file : {cue_filename, filename}) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, file));
    ASSERT_TRUE(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner));
  }

  SongList songs;
  for (int track = 1; track <= 2; ++track) {
    Song song = CueTrack(cue_filename, track);
    song.set_title(u"Track %1"_s.arg(track));
    songs << song;
  }
  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_filetype(Song::FileType::MPEG);
  song.set_title(u"Song"_s);
  song.set_playcount(5);
  song.set_rating(0.6F);
  songs << song;
  for (Song &collection_song : songs) {
    collection_song.set_directory_id(1);
    collection_song.set_mtime(1);
    collection_song.set_ctime(1);
    collection_song.set_filesize(1);
  }
  backend->AddOrUpdateSongs(songs);
  ASSERT_EQ(3, backend->GetAllSongs().count());

  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  QThreadPool::globalInstance()->waitForDone();

  Song saved_cue_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(cue_filename, &saved_cue_song).success());
  EXPECT_EQ(0U, saved_cue_song.playcount());
  EXPECT_FLOAT_EQ(-1.0F, saved_cue_song.rating());

  // The other songs are still saved.
  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, &saved_song).success());
  EXPECT_EQ(5U, saved_song.playcount());
  EXPECT_FLOAT_EQ(0.6F, saved_song.rating());

}

TEST_F(CollectionManagerTest, StatisticsSyncReportsFailedFilesOnceAndContinues) {

  const auto backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  Song song;
  for (const QString &name : {u"one.mp3"_s, u"two.mp3"_s}) {
    ASSERT_NO_FATAL_FAILURE(AddTestMp3(name, song));
    ASSERT_TRUE(QFile::remove(song.url().toLocalFile()));
  }
  ASSERT_NO_FATAL_FAILURE(AddTestMp3(u"available.mp3"_s, song));
  backend->UpdateSongRating(song.id(), 0.8F);

  QSignalSpy errors(collection_manager_, &CollectionManager::Error);
  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  ASSERT_EQ(1, errors.count());
  EXPECT_TRUE(errors.first().first().toString().contains(u"2 file"_s));
  Song saved;
  ASSERT_TRUE(TaggerTagLib().ReadFile(song.url().toLocalFile(), &saved).success());
  EXPECT_FLOAT_EQ(0.8F, saved.rating());

}

// A sync used to write every file twice, even when the play count and rating were unchanged.
TEST_F(CollectionManagerTest, SyncOnlyWritesFilesWithChangedPlaycountAndRating) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString unplayed_filename = temp_dir_.filePath(u"unplayed.mp3"_s);
  const QString played_filename = temp_dir_.filePath(u"played.mp3"_s);
  for (const QString &file : {unplayed_filename, played_filename}) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, file));
    ASSERT_TRUE(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner));
  }

  SongList songs;
  Song unplayed_song(Song::Source::Collection);
  unplayed_song.set_url(QUrl::fromLocalFile(unplayed_filename));
  unplayed_song.set_title(u"Unplayed"_s);
  songs << unplayed_song;
  Song played_song(Song::Source::Collection);
  played_song.set_url(QUrl::fromLocalFile(played_filename));
  played_song.set_title(u"Played"_s);
  played_song.set_playcount(5);
  played_song.set_rating(0.6F);
  songs << played_song;
  for (Song &collection_song : songs) {
    collection_song.set_filetype(Song::FileType::MPEG);
    collection_song.set_directory_id(1);
    collection_song.set_mtime(1);
    collection_song.set_ctime(1);
    collection_song.set_filesize(1);
  }
  backend->AddOrUpdateSongs(songs);
  ASSERT_EQ(2, backend->GetAllSongs().count());

  // The modification time is set back, so a write is seen even within the same second.
  const QDateTime old_time = QDateTime::currentDateTime().addDays(-1);
  const auto set_old_time = [&old_time](const QString &filename) {
    QFile file(filename);
    return file.open(QIODevice::ReadWrite) && file.setFileTime(old_time, QFileDevice::FileModificationTime);
  };
  const auto modified = [&old_time](const QString &filename) {
    return QFileInfo(filename).lastModified() != old_time;
  };
  ASSERT_TRUE(set_old_time(unplayed_filename));
  ASSERT_TRUE(set_old_time(played_filename));
  ASSERT_FALSE(modified(unplayed_filename));

  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  QThreadPool::globalInstance()->waitForDone();

  // The file without a play count and rating is not written, the other file is.
  EXPECT_FALSE(modified(unplayed_filename));
  EXPECT_TRUE(modified(played_filename));
  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(played_filename, &saved_song).success());
  EXPECT_EQ(5U, saved_song.playcount());
  EXPECT_FLOAT_EQ(0.6F, saved_song.rating());

  // Saving them again doesn't write the files, they already have them.
  ASSERT_TRUE(set_old_time(played_filename));
  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  QThreadPool::globalInstance()->waitForDone();
  EXPECT_FALSE(modified(unplayed_filename));
  EXPECT_FALSE(modified(played_filename));

}

// The lyrics of a CUE track are only saved to the database, not to the media file, which is shared by all the tracks of the CUE sheet.
TEST_F(CollectionManagerTest, LyricsOfCueTrackAreNotSavedToFile) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString filename = temp_dir_.filePath(u"album.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
  Song original_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, &original_song).success());

  Song song = CueTrack(filename, 2);
  song.set_directory_id(1);
  song.set_title(u"Track 2"_s);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  backend->AddOrUpdateSongs(SongList() << song);
  const SongList songs = backend->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  song = songs.first();

  // Like lyrics found automatically, with saving the lyrics to the files enabled.
  ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::DirectConnection, Q_ARG(int, song.id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, &saved_song).success());
  EXPECT_EQ(original_song.lyrics(), saved_song.lyrics());
  // The lyrics are still saved to the database.
  EXPECT_EQ(u"Lyrics"_s, backend->GetSongById(song.id()).lyrics());

}

// The pause and resume signals from the task manager can be received in another order than the tasks were started and finished when they are emitted from different threads.
// The collection watcher is only resumed when no task which blocks collection scans is running anymore.
TEST_F(CollectionManagerTest, WatcherPausedWhileBlockingTaskRuns) {

  const int delete_task_id = task_manager_->StartTask(u"Deleting files"_s);
  task_manager_->SetTaskBlocksCollectionScans(delete_task_id);
  EXPECT_TRUE(WatcherRescanPaused());

  const int organize_task_id = task_manager_->StartTask(u"Organizing files"_s);
  task_manager_->SetTaskBlocksCollectionScans(organize_task_id);
  task_manager_->SetTaskFinished(delete_task_id);
  EXPECT_TRUE(WatcherRescanPaused());

  // The resume signal for the finished delete is received after the pause signal for the organize, which is still running.
  Q_EMIT task_manager_->ResumeCollectionWatchers();
  EXPECT_TRUE(WatcherRescanPaused());

  task_manager_->SetTaskFinished(organize_task_id);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return !WatcherRescanPaused(); }, 5000));

  // A pause signal received after the task finished doesn't pause the collection watcher again.
  Q_EMIT task_manager_->PauseCollectionWatchers();
  EXPECT_FALSE(WatcherRescanPaused());

  ASSERT_TRUE(Exit());

}


TEST_F(CollectionManagerTest, FilterFollowsTheShownCollection) {

  const auto remove_collections = []() {
    Settings s;
    s.beginGroup(CollectionSettings::kSettingsGroup);
    s.remove(QLatin1String(CollectionSettings::kCollections));
    s.remove(QLatin1String(CollectionSettings::kCurrentCollection));
    s.endGroup();
  };
  remove_collections();
  const auto cleanup = qScopeGuard(remove_collections);

  const QString music_path = temp_dir_.filePath(u"Music"_s);
  const QString books_path = temp_dir_.filePath(u"Audiobooks"_s);
  ASSERT_TRUE(QDir().mkpath(music_path));
  ASSERT_TRUE(QDir().mkpath(books_path));

  CollectionList::Item music;
  music.id = 1;
  music.name = u"Music"_s;
  music.paths << music_path;
  CollectionList::Item books;
  books.id = 2;
  books.name = u"Audiobooks"_s;
  books.paths << books_path;
  CollectionList::Save(CollectionList::ItemList() << music << books);
  CollectionList::SaveCurrentId(1);
  collection_manager_->ReloadSettings();

  CollectionFilter *filter = collection_manager_->model()->filter();
  CollectionList *collection_list = collection_manager_->collection_list();
  ASSERT_EQ(2, collection_list->count());
  EXPECT_TRUE(filter->filters_directories());
  EXPECT_TRUE(filter->filter_directory_ids().isEmpty());

  // The filter follows the directories when they're added to the collection database.
  CollectionDirectoryModel *directory_model = collection_manager_->model()->directory_model();
  collection_manager_->backend()->AddDirectoryAsync(music_path);
  collection_manager_->backend()->AddDirectoryAsync(books_path);
  QElapsedTimer timer;
  timer.start();
  while (directory_model->rowCount() < 2 && timer.elapsed() < 10000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
  }
  ASSERT_EQ(2, directory_model->rowCount());
  int music_directory_id = -1;
  int books_directory_id = -1;
  for (const CollectionDirectory &directory : directory_model->directories()) {
    if (directory.path == music_path) music_directory_id = directory.id;
    if (directory.path == books_path) books_directory_id = directory.id;
  }
  EXPECT_EQ(QSet<int>() << music_directory_id, filter->filter_directory_ids());

  collection_list->SetCurrent(2);
  EXPECT_EQ(QSet<int>() << books_directory_id, filter->filter_directory_ids());

  collection_list->SetCurrent(CollectionList::kAllCollectionsId);
  EXPECT_FALSE(filter->filters_directories());

  // Showing a song of another collection shows its collection, but not when all collections are shown.
  collection_manager_->SelectCollectionOfDirectory(books_directory_id);
  EXPECT_EQ(CollectionList::kAllCollectionsId, collection_list->current_id());
  collection_list->SetCurrent(1);
  collection_manager_->SelectCollectionOfDirectory(books_directory_id);
  EXPECT_EQ(2, collection_list->current_id());
  EXPECT_EQ(QSet<int>() << books_directory_id, filter->filter_directory_ids());

  // With only one collection, all songs are shown.
  CollectionList::Save(CollectionList::ItemList() << music);
  collection_manager_->ReloadSettings();
  EXPECT_FALSE(filter->filters_directories());

  ASSERT_TRUE(Exit());

}

}  // namespace
