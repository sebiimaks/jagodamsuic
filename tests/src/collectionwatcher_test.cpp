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

#include "config.h"

#include <memory>
#include <future>
#include <thread>
#include <chrono>

#include <algorithm>
#include <cmath>

#include <gst/gst.h>

#include "gtest_include.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QIODevice>
#include <QMap>
#include <QList>
#include <QPair>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QHash>
#include <QImage>
#include <QSet>
#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QTemporaryDir>
#include <QProcess>
#include <QProcessEnvironment>
#include <QThread>
#include <QTimer>
#include <QSqlDatabase>
#include <QSqlQuery>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "tagger/taggerclient.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "collection/collectiondirectory.h"
#include "collection/collectionwatcher.h"
#include "core/filesystemwatcherinterface.h"
#include "constants/collectionsettings.h"
#include "constants/timeconstants.h"
#include "core/settings.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static,returning-void-expression

class CollectionWatcherTestAccess {
 public:
  static void MarkAsNetworkRoot(CollectionWatcher &watcher, const CollectionDirectory &dir) { watcher.SetNetworkDirectory(dir, true); }
  static void IncrementalScanCheck(CollectionWatcher &watcher) { watcher.IncrementalScanCheck(); }
  static void FullScan(CollectionWatcher &watcher) { watcher.FullScanNow(); }
  static qint64 LastScanTime(const CollectionWatcher &watcher, const int id = 1) { return watcher.last_scan_times_.value(id); }
  static void SetLastScanTime(CollectionWatcher &watcher, const qint64 time, const int id = 1) { watcher.last_scan_times_[id] = time; }
  static qint64 PeriodicScanInterval(const CollectionWatcher &watcher) { return watcher.periodic_scan_timer_->interval(); }
};

namespace {

// Sets a collection setting, and removes it again when it goes out of scope, also when a test returns early because an assertion failed, the settings are shared by all the tests.
class ScopedCollectionSetting {
 public:
  explicit ScopedCollectionSetting(const char *key, const QVariant &value) : key_(key) {
    Settings s;
    s.beginGroup(CollectionSettings::kSettingsGroup);
    s.setValue(key_, value);
    s.endGroup();
  }
  ~ScopedCollectionSetting() {
    Settings s;
    s.beginGroup(CollectionSettings::kSettingsGroup);
    s.remove(key_);
    s.endGroup();
  }

 private:
  Q_DISABLE_COPY_MOVE(ScopedCollectionSetting)
  const char *key_;
};

class CollectionWatcherTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // For the fingerprints with Chromaprint.
    gst_init(nullptr, nullptr);
    tagger_client_thread_ = new QThread();
    tagger_client_ = SharedPtr<TaggerClient>(new TaggerClient(), [](TaggerClient *tagger_client) { tagger_client->deleteLater(); });
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();

    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  }

  void TearDown() override {
    backend_.reset();
    database_.reset();
    tagger_client_.reset();
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  // Scans the directory like a newly added collection directory, and returns the songs found.
  SongList ScanDirectory(const QString &path) {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    QSignalSpy spy(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
    CollectionDirectory dir;
    dir.id = 1;
    dir.path = path;
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
    SongList songs;
    for (const QList<QVariant> &arguments : std::as_const(spy)) {
      songs << arguments.at(0).value<SongList>();
    }
    return songs;
  }

  // Reproduce rows saved by older releases that treated a nested symlink as the
  // collection root. Today's scan handler correctly rejects that mismatched root.
  void SeedLegacyLinkedDirectory(const QString &path) {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateSongs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    CollectionDirectory linked;
    linked.id = 1;
    linked.path = path;
    watcher.AddDirectory(linked, CollectionSubdirectoryList());
    ASSERT_FALSE(backend_->SubdirsInDirectory(linked.id).isEmpty());
  }

  // Scans the directory like the collection does, storing the songs in the collection backend.
  // Returns the number of songs which were added or updated, deleted, marked unavailable and rescanned without changes.
  struct ScanResult {
    int new_or_updated = 0;
    int deleted = 0;
    int unavailable = 0;
    int touched = 0;
    int readded = 0;
  };
  // With subdirectories, only those are scanned, in that order, in one transaction, like the incremental scan on startup, their mtime is not set, so they are always scanned.
  ScanResult ScanDirectoryToCollection(const QString &path, const bool song_tracking = false, const QStringList &subdirectories = QStringList()) {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    if (song_tracking) {
      // The settings are in a temporary directory for the tests, the setting is removed again after the scan.
      Settings s;
      s.beginGroup(CollectionSettings::kSettingsGroup);
      s.setValue(CollectionSettings::kSongTracking, true);
      s.endGroup();
      watcher.ReloadSettingsAsync();
      QCoreApplication::processEvents();
    }
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
    QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    // Like CollectionManager, songs which are restored without changes are marked available again.
    QObject::connect(&watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
    QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
    QSignalSpy spy_deleted(&watcher, &CollectionWatcher::SongsDeleted);
    QSignalSpy spy_unavailable(&watcher, &CollectionWatcher::SongsUnavailable);
    QSignalSpy spy_touched(&watcher, &CollectionWatcher::SongsMTimeUpdated);
    QSignalSpy spy_readded(&watcher, &CollectionWatcher::SongsReadded);
    CollectionDirectory dir;
    dir.id = 1;
    dir.path = path;
    CollectionSubdirectoryList subdirs;
    for (const QString &subdirectory : subdirectories) {
      CollectionSubdirectory subdir;
      subdir.directory_id = dir.id;
      subdir.path = subdirectory;
      subdirs << subdir;
    }
    watcher.AddDirectory(dir, subdirs);
    ScanResult result;
    for (const QList<QVariant> &arguments : std::as_const(spy_new_or_updated)) result.new_or_updated += static_cast<int>(arguments.at(0).value<SongList>().count());
    for (const QList<QVariant> &arguments : std::as_const(spy_deleted)) result.deleted += static_cast<int>(arguments.at(0).value<SongList>().count());
    for (const QList<QVariant> &arguments : std::as_const(spy_unavailable)) result.unavailable += static_cast<int>(arguments.at(0).value<SongList>().count());
    for (const QList<QVariant> &arguments : std::as_const(spy_touched)) result.touched += static_cast<int>(arguments.at(0).value<SongList>().count());
    for (const QList<QVariant> &arguments : std::as_const(spy_readded)) result.readded += static_cast<int>(arguments.at(0).value<SongList>().count());
    if (song_tracking) {
      Settings s;
      s.beginGroup(CollectionSettings::kSettingsGroup);
      s.remove(CollectionSettings::kSongTracking);
      s.endGroup();
    }
    return result;
  }

  // Creates the directory with CD1.mp3, CD2.mp3 and Album.cue with songs for both media files.
  static void CreateAlbumWithCueSheet(const QTemporaryDir &temp_dir) {
    for (const QString &filename : QStringList{u"CD1.mp3"_s, u"CD2.mp3"_s}) {
      ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
      // Files copied from the resources are read-only.
      ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    }
    QByteArray cue;
    cue += "PERFORMER \"Artist\"\n";
    cue += "TITLE \"Album\"\n";
    cue += "FILE \"CD1.mp3\" MP3\n";
    cue += "  TRACK 01 AUDIO\n";
    cue += "    TITLE \"First\"\n";
    cue += "    INDEX 01 00:00:00\n";
    cue += "  TRACK 02 AUDIO\n";
    cue += "    TITLE \"Second\"\n";
    cue += "    INDEX 01 00:01:00\n";
    cue += "FILE \"CD2.mp3\" MP3\n";
    cue += "  TRACK 03 AUDIO\n";
    cue += "    TITLE \"Third\"\n";
    cue += "    INDEX 01 00:00:00\n";
    QFile cue_file(temp_dir.filePath(u"Album.cue"_s));
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    ASSERT_EQ(cue.size(), cue_file.write(cue));
    cue_file.close();
  }

  // Returns the titles of the available songs, with the CUE sheet path, and the number of unavailable songs.
  QStringList AvailableSongs(int *unavailable = nullptr) const {
    QStringList songs;
    int unavailable_songs = 0;
    const SongList all_songs = backend_->GetAllSongs();
    for (const Song &song : all_songs) {
      if (song.unavailable()) {
        ++unavailable_songs;
      }
      else {
        songs << song.title() + u'|' + song.cue_path();
      }
    }
    songs.sort();
    if (unavailable) *unavailable = unavailable_songs;
    return songs;
  }

  static void WriteFile(const QString &filename, const QByteArray &data) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  // Makes the file unreadable, returns false when it can still be read, for example when the test is running as root.
  static bool MakeUnreadable(const QString &filename) {
    if (!QFile::setPermissions(filename, QFile::Permissions())) return false;
    QFile file(filename);
    if (file.open(QIODevice::ReadOnly)) {
      MakeReadable(filename);
      return false;
    }
    return true;
  }

  // Writes a mono 16-bit WAV file with tones changing every 100 ms, long enough for a fingerprint, the seed makes a different file.
  static void WriteWavFile(const QString &filename, const quint32 seed, const int seconds = 20) {
    constexpr int sample_rate = 44100;
    const quint32 samples = static_cast<quint32>(sample_rate * seconds);
    QByteArray data;
    data.reserve(static_cast<qsizetype>(samples * 2 + 44));
    const auto append_u32 = [&data](const quint32 value) { for (int i = 0; i < 4; ++i) data.append(static_cast<char>((value >> (i * 8)) & 0xFF)); };
    const auto append_u16 = [&data](const quint16 value) { data.append(static_cast<char>(value & 0xFF)); data.append(static_cast<char>((value >> 8) & 0xFF)); };
    data.append("RIFF");
    append_u32(36 + samples * 2);
    data.append("WAVEfmt ");
    append_u32(16);
    append_u16(1);
    append_u16(1);
    append_u32(sample_rate);
    append_u32(sample_rate * 2);
    append_u16(2);
    append_u16(16);
    data.append("data");
    append_u32(samples * 2);
    quint32 state = seed;
    double frequency = 440.0;
    double phase = 0.0;
    for (quint32 i = 0; i < samples; ++i) {
      if (i % (sample_rate / 10) == 0) {
        state = state * 1664525U + 1013904223U;
        frequency = 200.0 + static_cast<double>(state % 2000U);
      }
      phase += 2.0 * M_PI * frequency / sample_rate;
      append_u16(static_cast<quint16>(static_cast<qint16>(std::sin(phase) * 12000.0)));
    }
    WriteFile(filename, data);
  }

  static void SetModificationTime(const QString &filename, const QDateTime &mtime) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::ReadWrite));
    ASSERT_TRUE(file.setFileTime(mtime, QFileDevice::FileModificationTime));
    file.close();
  }

  static void MakeReadable(const QString &filename) {
    QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser);
  }

  void ConnectWatcherToBackend(CollectionWatcher *watcher) {
    QObject::connect(watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
    QObject::connect(watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
    QObject::connect(watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  }

  // Writes tags directly to the fixture without sending the collection any notification, as an external tag editor would.
  static void EditFlacTags(const Song &original) {
    Song changed = original;
    changed.set_title(u"External title"_s);
    changed.set_artist(u"External artist"_s);
    changed.set_albumartist(u"External album artist"_s);
    changed.set_album(u"External album"_s);
    TaggerTagLib external_tagger;
    ASSERT_TRUE(external_tagger.WriteFile(original.url().toLocalFile(), changed, SaveTagsOption::Tags, SaveTagCoverData(), TagID3v2Version::Default).success());
    Song reread;
    ASSERT_TRUE(external_tagger.ReadFile(original.url().toLocalFile(), &reread).success());
    ASSERT_EQ(changed.title(), reread.title());
    ASSERT_EQ(changed.artist(), reread.artist());
    ASSERT_EQ(changed.albumartist(), reread.albumartist());
    ASSERT_EQ(changed.album(), reread.album());
  }

  void CheckForcedFlacRescan(const bool unavailable, const bool selected_song) {
    QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
    ASSERT_TRUE(temp_dir.isValid());
    const QString filename = temp_dir.filePath(u"01.flac"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
    MakeReadable(filename);
    const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
    backend_->AddDirectory(temp_dir.path());
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    ConnectWatcherToBackend(&watcher);
    CollectionDirectory dir;
    dir.id = 1;
    dir.path = temp_dir.path();
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
    const SongList initial = backend_->GetAllSongs();
    ASSERT_EQ(1, initial.count());
    const Song original = initial.first();
    ASSERT_NE(u"External title"_s, original.title());
    if (unavailable) backend_->MarkSongsUnavailable(initial, true);

    EditFlacTags(original);
    ASSERT_FALSE(HasFatalFailure());
    SetModificationTime(filename, QDateTime::fromSecsSinceEpoch(original.mtime()));
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(original.mtime(), QFileInfo(filename).lastModified().toSecsSinceEpoch());
    ASSERT_EQ(original.title(), backend_->GetSongById(original.id()).title());

    QSignalSpy changed(&*backend_, &CollectionBackend::SongsChanged);
    QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
    QString persisted_title_at_completion;
    QObject::connect(&watcher, &CollectionWatcher::ManualScanFinished, &watcher, [this, &persisted_title_at_completion, original]() { persisted_title_at_completion = backend_->GetSongById(original.id()).title(); });
    if (selected_song) watcher.RescanSongsAsync(initial, 41);
    else watcher.FullScanAsync(41);
    ASSERT_TRUE(finished.wait(10000));
    ASSERT_EQ(1, finished.count());
    EXPECT_EQ(41U, finished.first().at(0).toULongLong());
    EXPECT_TRUE(finished.first().at(1).toString().contains(u"tag changes found for 1 tracks"_s));
    EXPECT_EQ(u"External title"_s, persisted_title_at_completion);
    ASSERT_EQ(1, changed.count());
    const SongList notified = changed.first().at(0).value<SongList>();
    ASSERT_EQ(1, notified.count());
    EXPECT_EQ(original.id(), notified.first().id());
    EXPECT_EQ(u"External title"_s, notified.first().title());

    const Song stored = backend_->GetSongById(original.id());
    EXPECT_EQ(u"External title"_s, stored.title());
    EXPECT_EQ(u"External artist"_s, stored.artist());
    EXPECT_EQ(u"External album artist"_s, stored.albumartist());
    EXPECT_EQ(u"External album"_s, stored.album());
    EXPECT_FALSE(stored.unavailable());
    EXPECT_EQ(original.mtime(), stored.mtime());
    EXPECT_EQ(1, backend_->GetAllSongs().count());
  }

  QThread *tagger_client_thread_ = nullptr;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> backend_;
};

TEST_F(CollectionWatcherTest, QueuedDiscoveriesCannotEnterAReplacementDirectory) {
  QTemporaryDir old_root(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  QTemporaryDir new_root(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(old_root.isValid());
  ASSERT_TRUE(new_root.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, old_root.filePath(u"01.flac"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, new_root.filePath(u"02.flac"_s)));
  MakeReadable(old_root.filePath(u"01.flac"_s));
  MakeReadable(new_root.filePath(u"02.flac"_s));
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs, Qt::QueuedConnection);
  QSignalSpy discovered(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  QSignalSpy added(&*backend_, &CollectionBackend::SongsAdded);
  backend_->AddDirectory(old_root.path());
  const CollectionDirectoryList old_dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, old_dirs.size());
  watcher.AddDirectory(old_dirs.constFirst(), CollectionSubdirectoryList());
  ASSERT_EQ(1, discovered.size());

  // Reuse the directory ID before the backend receives the first scan's results.
  backend_->RemoveDirectory(old_dirs.constFirst());
  backend_->AddDirectory(new_root.path());
  const CollectionDirectoryList new_dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, new_dirs.size());
  ASSERT_EQ(old_dirs.constFirst().id, new_dirs.constFirst().id);
  QCoreApplication::processEvents();
  EXPECT_TRUE(added.isEmpty());
  EXPECT_TRUE(backend_->GetAllSongs().isEmpty());

  watcher.RemoveDirectory(old_dirs.constFirst());
  watcher.AddDirectory(new_dirs.constFirst(), CollectionSubdirectoryList());
  QCoreApplication::processEvents();
  ASSERT_EQ(1, added.size());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(new_root.filePath(u"02.flac"_s), songs.constFirst().url().toLocalFile());
}

TEST_F(CollectionWatcherTest, FullScanReadsExternallyChangedFlacTagsWithPreservedMtime) {
  CheckForcedFlacRescan(false, false);
}

TEST_F(CollectionWatcherTest, FullScanReadsReturningFlacTagsWithPreservedMtime) {
  CheckForcedFlacRescan(true, false);
}

TEST_F(CollectionWatcherTest, SelectedRescanReadsReturningFlacTagsWithPreservedMtime) {
  CheckForcedFlacRescan(true, true);
}

TEST_F(CollectionWatcherTest, SelectedRescanPersistsFlacSortTagsWhenNamesAndMtimeStayTheSame) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"01.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  MakeReadable(filename);
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, dirs.size());
  watcher.AddDirectory(dirs.constFirst(), CollectionSubdirectoryList());
  const SongList initial = backend_->GetAllSongs();
  ASSERT_EQ(1, initial.size());
  const Song original = initial.constFirst();

  Song edited = original;
  edited.set_artistsort(u"A sort artist"_s);
  edited.set_albumartistsort(u"B sort album artist"_s);
  edited.set_albumsort(u"C sort album"_s);
  TaggerTagLib external_tagger;
  ASSERT_TRUE(external_tagger.WriteFile(filename, edited, SaveTagsOption::Tags, SaveTagCoverData(), TagID3v2Version::Default).success());
  ASSERT_NO_FATAL_FAILURE(SetModificationTime(filename, QDateTime::fromSecsSinceEpoch(original.mtime())));
  QSignalSpy changed(&*backend_, &CollectionBackend::SongsChanged);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.RescanSongsAsync(initial, 54);
  ASSERT_TRUE(finished.wait(10000));

  ASSERT_EQ(1, changed.size());
  const SongList notified = changed.constFirst().at(0).value<SongList>();
  ASSERT_EQ(1, notified.size());
  for (const Song &song : {notified.constFirst(), backend_->GetSongById(original.id())}) {
    EXPECT_EQ(original.id(), song.id());
    EXPECT_EQ(original.mtime(), song.mtime());
    EXPECT_EQ(original.artist(), song.artist());
    EXPECT_EQ(original.albumartist(), song.albumartist());
    EXPECT_EQ(original.album(), song.album());
    EXPECT_EQ(edited.artistsort(), song.artistsort());
    EXPECT_EQ(edited.albumartistsort(), song.albumartistsort());
    EXPECT_EQ(edited.albumsort(), song.albumsort());
  }
}

TEST_F(CollectionWatcherTest, ManualIncrementalScanChecksFilesWhenParentMtimeIsUnchanged) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"01.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  MakeReadable(filename);
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  const SongList initial = backend_->GetAllSongs();
  ASSERT_EQ(1, initial.count());
  EditFlacTags(initial.first());
  ASSERT_FALSE(HasFatalFailure());
  SetModificationTime(filename, QDateTime::fromSecsSinceEpoch(initial.first().mtime() + 10));
  ASSERT_FALSE(HasFatalFailure());
  // Model an unchanged parent timestamp even on filesystems where the tag writer replaces the file.
  CollectionSubdirectory subdir;
  subdir.directory_id = dir.id;
  subdir.path = dir.path;
  subdir.mtime = QFileInfo(dir.path).lastModified().toSecsSinceEpoch();
  backend_->AddOrUpdateSubdirs({subdir});

  QSignalSpy changed(&*backend_, &CollectionBackend::SongsChanged);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.IncrementalScanAsync(42);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_EQ(1, changed.count());
  EXPECT_EQ(u"External title"_s, backend_->GetSongById(initial.first().id()).title());
  EXPECT_EQ(42U, finished.first().at(0).toULongLong());
  EXPECT_TRUE(finished.first().at(1).toString().contains(u"tag changes found for 1 tracks"_s));
}

TEST(CollectionWatcherNetworkTest, NetworkFileSystemsAreNotWatched) {
  // The names of network file systems on macOS, Linux and BSD.
  for (const char *filesystem_type : {"smbfs", "cifs", "smb3", "nfs", "nfs4", "afpfs", "webdav", "fuse.sshfs"}) {
    EXPECT_TRUE(CollectionWatcher::IsNetworkFileSystem(filesystem_type)) << filesystem_type;
  }
  EXPECT_TRUE(CollectionWatcher::IsNetworkFileSystem("SMBFS"));
  for (const char *filesystem_type : {"apfs", "hfs", "ext4", "btrfs", "xfs", "msdos", "exfat", "fuse.portal"}) {
    EXPECT_FALSE(CollectionWatcher::IsNetworkFileSystem(filesystem_type)) << filesystem_type;
  }
  EXPECT_FALSE(CollectionWatcher::IsNetworkFileSystem(QByteArray()));
}

TEST_F(CollectionWatcherTest, ScanProgressCountsTheKnownFolders) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  for (const QString &album : {u"Album 1"_s, u"Album 2"_s, u"Album 3"_s}) {
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(album));
    const QString filename = temp_dir.filePath(album + u"/01.flac"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
    MakeReadable(filename);
  }
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(3, backend_->GetAllSongs().count());
  ASSERT_EQ(4, backend_->SubdirsInDirectory(1).count());

  // The progress of an update is counted in the folders known from the collection, without counting their files on disk first.
  quint64 last_progress = 0;
  quint64 progress_max = 0;
  QString last_progress_text;
  const QMetaObject::Connection connection = QObject::connect(&*task_manager_, &TaskManager::TasksChanged, &*task_manager_, [this, &last_progress, &progress_max, &last_progress_text]() {
    for (const TaskManager::Task &task : task_manager_->GetTasks()) {
      EXPECT_LE(task.progress, task.progress_max);
      last_progress = task.progress;
      progress_max = qMax(progress_max, task.progress_max);
      last_progress_text = task.progress_text;
    }
  }, Qt::DirectConnection);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.IncrementalScanAsync(48);
  const bool scan_finished = finished.wait(10000);
  QObject::disconnect(connection);
  ASSERT_TRUE(scan_finished);
  EXPECT_EQ(4U, progress_max);
  EXPECT_EQ(4U, last_progress);
  EXPECT_EQ(u"folder 4 of 4"_s, last_progress_text);
  EXPECT_TRUE(finished.first().at(1).toString().contains(u"3 files checked"_s));
}

TEST_F(CollectionWatcherTest, RescanSongsUsesOneScanForEachCollectionDirectory) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const QStringList selected = {u"First/A"_s, u"Second/A"_s, u"First/B"_s, u"Second/B"_s};
  QStringList folders = selected;
  folders.append(u"First/Other"_s);
  for (const QString &folder : std::as_const(folders)) {
    ASSERT_TRUE(QDir(temp_dir.path()).mkpath(folder));
    const QString filename = temp_dir.filePath(folder + u"/01.flac"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
    MakeReadable(filename);
  }

  backend_->AddDirectory(temp_dir.filePath(u"First"_s));
  backend_->AddDirectory(temp_dir.filePath(u"Second"_s));
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(2, dirs.size());
  for (const CollectionDirectory &dir : dirs) watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(folders.size(), backend_->GetAllSongs().size());

  // Interleave the two collections. Only selected folders should pick up
  // both the external tag edits (with unchanged timestamps) and new files.
  SongList songs;
  for (const QString &folder : std::as_const(folders)) {
    const QString filename = temp_dir.filePath(folder + u"/01.flac"_s);
    const Song song = backend_->GetSongByUrl(QUrl::fromLocalFile(filename));
    ASSERT_TRUE(song.is_valid());
    if (selected.contains(folder)) songs << song;
    ASSERT_NO_FATAL_FAILURE(EditFlacTags(song));
    ASSERT_NO_FATAL_FAILURE(SetModificationTime(filename, QDateTime::fromSecsSinceEpoch(song.mtime())));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(folder + u"/02.flac"_s)));
  }
  songs << songs.constFirst();
  QSignalSpy started(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy manual_started(&watcher, &CollectionWatcher::ManualScanStarted);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.RescanSongsAsync(songs, 55);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_EQ(2, started.size());
  ASSERT_EQ(1, manual_started.size());
  EXPECT_EQ(55U, manual_started.constFirst().at(0).toULongLong());
  ASSERT_EQ(1, finished.size());
  EXPECT_EQ(55U, finished.constFirst().at(0).toULongLong());
  EXPECT_TRUE(finished.constFirst().at(1).toString().contains(u"8 files checked"_s));
  for (const QString &folder : std::as_const(folders)) {
    const Song original = backend_->GetSongByUrl(QUrl::fromLocalFile(temp_dir.filePath(folder + u"/01.flac"_s)));
    ASSERT_TRUE(original.is_valid());
    EXPECT_EQ(selected.contains(folder), original.title() == u"External title"_s);
    const Song added = backend_->GetSongByUrl(QUrl::fromLocalFile(temp_dir.filePath(folder + u"/02.flac"_s)));
    EXPECT_EQ(selected.contains(folder), added.is_valid());
  }
}

TEST_F(CollectionWatcherTest, PausedSelectedRescanFollowsMoveToExistingSiblingFolder) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  for (const QString &folder : {u"Old"_s, u"New"_s, u"Other"_s, u"Unindexed"_s}) {
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(folder));
  }
  const QString original = temp_dir.filePath(u"Old/01.flac"_s);
  const QString destination = temp_dir.filePath(u"New/01.flac"_s);
  const QString other_file = temp_dir.filePath(u"Other/01.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, original));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, other_file));
  MakeReadable(original);
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  watcher.AddDirectory(backend_->GetAllDirectories().constFirst(), {});
  const Song song = backend_->GetSongByUrl(QUrl::fromLocalFile(original));
  ASSERT_TRUE(song.is_valid());
  Song wrong_source = backend_->GetSongByUrl(QUrl::fromLocalFile(other_file));
  ASSERT_TRUE(wrong_source.is_valid());
  wrong_source.set_source(Song::Source::LocalFile);
  Song unindexed = song;
  unindexed.set_id(-1);
  unindexed.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"Unindexed/02.flac"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, unindexed.url().toLocalFile()));

  watcher.SetRescanPaused(true);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.RescanSongsAsync({song, wrong_source, unindexed}, 56);
  QCoreApplication::processEvents();
  ASSERT_TRUE(finished.isEmpty());
  ASSERT_TRUE(QFile::rename(original, destination));
  backend_->SongPathChanged(song, QFileInfo(destination), song.directory_id());
  ASSERT_NO_FATAL_FAILURE(EditFlacTags(backend_->GetSongById(song.id())));
  watcher.SetRescanPaused(false);
  ASSERT_EQ(1, finished.size());
  EXPECT_EQ(56U, finished.constFirst().at(0).toULongLong());
  EXPECT_TRUE(finished.constFirst().at(1).toString().contains(u"2 files checked"_s));
  EXPECT_EQ(u"External title"_s, backend_->GetSongById(song.id()).title());
  EXPECT_TRUE(backend_->GetSongByUrl(unindexed.url()).is_valid());
}

TEST_F(CollectionWatcherTest, PausedSelectedRescanFollowsMoveAfterOldRootIsRemoved) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const QString old_root = temp_dir.filePath(u"Old"_s);
  const QString new_root = temp_dir.filePath(u"New"_s);
  ASSERT_TRUE(QDir().mkdir(old_root));
  ASSERT_TRUE(QDir().mkdir(new_root));
  const QString original = old_root + u"/01.flac"_s;
  const QString destination = new_root + u"/01.flac"_s;
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, original));
  MakeReadable(original);
  backend_->AddDirectory(old_root);
  backend_->AddDirectory(new_root);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(2, dirs.size());
  for (const CollectionDirectory &dir : dirs) watcher.AddDirectory(dir, {});
  const CollectionDirectory old_dir = dirs.first().path == old_root ? dirs.first() : dirs.last();
  const CollectionDirectory new_dir = dirs.first().path == new_root ? dirs.first() : dirs.last();
  const Song song = backend_->GetSongByUrl(QUrl::fromLocalFile(original));
  ASSERT_TRUE(song.is_valid());

  watcher.SetRescanPaused(true);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.RescanSongsAsync({song}, 57);
  QCoreApplication::processEvents();
  ASSERT_TRUE(finished.isEmpty());
  ASSERT_TRUE(QFile::rename(original, destination));
  backend_->SongPathChanged(song, QFileInfo(destination), new_dir.id);
  backend_->RemoveDirectory(old_dir);
  watcher.RemoveDirectory(old_dir);
  const Song moved = backend_->GetSongById(song.id());
  ASSERT_EQ(new_dir.id, moved.directory_id());
  ASSERT_NO_FATAL_FAILURE(EditFlacTags(moved));
  watcher.SetRescanPaused(false);
  ASSERT_EQ(1, finished.size());
  EXPECT_EQ(57U, finished.first().at(0).toULongLong());
  EXPECT_TRUE(finished.first().at(1).toString().contains(u"1 files checked"_s));
  EXPECT_EQ(u"External title"_s, backend_->GetSongById(song.id()).title());
}

#ifdef Q_OS_UNIX
TEST_F(CollectionWatcherTest, SelectedRescanUsesRegisteredFolderOnceForRootAlias) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const QString root = temp_dir.filePath(u"Music"_s);
  const QString alias = temp_dir.filePath(u"Alias"_s);
  ASSERT_TRUE(QDir().mkpath(root + u"/Album"_s));
  ASSERT_TRUE(QFile::link(root, alias));
  const QString filename = root + u"/Album/01.flac"_s;
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  MakeReadable(filename);
  backend_->AddDirectory(root);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  watcher.AddDirectory(backend_->GetAllDirectories().constFirst(), {});
  const Song song = backend_->GetSongByUrl(QUrl::fromLocalFile(filename));
  ASSERT_TRUE(song.is_valid());
  ASSERT_NO_FATAL_FAILURE(EditFlacTags(song));
  Song aliased = song;
  aliased.set_url(QUrl::fromLocalFile(alias + u"/Album/01.flac"_s));
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.RescanSongsAsync({aliased, song}, 58);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_TRUE(finished.first().at(1).toString().contains(u"1 files checked"_s));
  ASSERT_EQ(1, backend_->GetAllSongs().size());
  const Song saved = backend_->GetSongById(song.id());
  EXPECT_EQ(song.url(), saved.url());
  EXPECT_EQ(u"External title"_s, saved.title());
}
#endif

TEST_F(CollectionWatcherTest, SelectedRescanRecreatesMissingSubdirectoryAndDeduplicatesParents) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"Album"_s));
  const QString filename = temp_dir.filePath(u"Album/01.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  MakeReadable(filename);
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  const SongList initial = backend_->GetAllSongs();
  ASSERT_EQ(1, initial.count());
  CollectionSubdirectory missing;
  missing.directory_id = dir.id;
  missing.path = QFileInfo(filename).absolutePath();
  backend_->DeleteSubdirs({missing});
  ASSERT_EQ(1, backend_->SubdirsInDirectory(dir.id).count());
  EditFlacTags(initial.first());
  ASSERT_FALSE(HasFatalFailure());
  SetModificationTime(filename, QDateTime::fromSecsSinceEpoch(initial.first().mtime()));
  ASSERT_FALSE(HasFatalFailure());

  QSignalSpy changed(&*backend_, &CollectionBackend::SongsChanged);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.RescanSongsAsync({initial.first(), initial.first()}, 43);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_EQ(1, changed.count());
  EXPECT_EQ(u"External title"_s, backend_->GetSongById(initial.first().id()).title());
  EXPECT_EQ(2, backend_->SubdirsInDirectory(dir.id).count());
  EXPECT_TRUE(finished.first().at(1).toString().contains(u"1 files checked"_s));
  EXPECT_EQ(1, backend_->GetAllSongs().count());
}

TEST_F(CollectionWatcherTest, SelectedRescanRejectsSongsOutsideTheirCollectionScope) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"Collection"_s));
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"Collection-other"_s));
  const QString filename = temp_dir.filePath(u"Collection/01.flac"_s);
  const QString outside_filename = temp_dir.filePath(u"Collection-other/02.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, outside_filename));
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(temp_dir.filePath(u"Collection"_s));
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.filePath(u"Collection"_s);
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  const SongList initial = backend_->GetAllSongs();
  ASSERT_EQ(1, initial.count());
  Song outside = initial.first();
  outside.set_url(QUrl::fromLocalFile(outside_filename));
  Song traversal = outside;
  traversal.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"Collection/../Collection-other/02.flac"_s)));
  Song wrong_collection = initial.first();
  wrong_collection.set_directory_id(999);
  Song wrong_source = initial.first();
  wrong_source.set_source(Song::Source::LocalFile);
  Song remote = initial.first();
  remote.set_url(QUrl(u"https://example.invalid/01.flac"_s));
  QSignalSpy started(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  const SongList invalid = {outside, traversal, wrong_collection, wrong_source, remote};
  watcher.RescanSongsAsync(invalid, 44);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_TRUE(started.isEmpty());
  EXPECT_EQ(1, backend_->GetAllSongs().count());
  EXPECT_TRUE(finished.first().at(1).toString().contains(u"No matching local collection folders"_s));

  // The copied song IDs must not bypass these checks when a pause ends.
  watcher.SetRescanPaused(true);
  watcher.RescanSongsAsync(invalid, 45);
  QCoreApplication::processEvents();
  ASSERT_EQ(1, finished.size());
  watcher.SetRescanPaused(false);
  ASSERT_EQ(2, finished.size());
  EXPECT_TRUE(started.isEmpty());
  EXPECT_TRUE(finished.last().at(1).toString().contains(u"No matching local collection folders"_s));
}

TEST_F(CollectionWatcherTest, SelectedRescanAcceptsDifferentStoredParentSpelling) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"01.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  MakeReadable(filename);
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  const SongList initial = backend_->GetAllSongs();
  ASSERT_EQ(1, initial.count());
  {
    QSqlQuery query(database_->Connect());
    ASSERT_TRUE(query.prepare(QStringLiteral("UPDATE %1 SET path = :path WHERE directory_id = 1").arg(QLatin1String(CollectionManager::kSubdirsTable))));
    query.bindValue(u":path"_s, QString(dir.path + u"/."_s));
    ASSERT_TRUE(query.exec());
  }
  ASSERT_EQ(dir.path + u"/."_s, backend_->SubdirsInDirectory(1).first().path);
  EditFlacTags(initial.first());
  ASSERT_FALSE(HasFatalFailure());
  QSignalSpy changed(&*backend_, &CollectionBackend::SongsChanged);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.RescanSongsAsync(initial, 47);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_EQ(1, changed.count());
  EXPECT_EQ(u"External title"_s, backend_->GetSongById(initial.first().id()).title());
  EXPECT_EQ(1, backend_->GetAllSongs().count());
}

TEST_F(CollectionWatcherTest, ManualScanReportsNoFoldersAndCancellation) {
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  QSignalSpy compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  watcher.FullScanAsync();
  ASSERT_TRUE(compilations.wait(10000));
  EXPECT_TRUE(finished.isEmpty());
  watcher.FullScanAsync(45);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_EQ(u"No collection folders are available to scan."_s, finished.first().at(1).toString());
  watcher.Abort();
  watcher.IncrementalScanAsync(46);
  ASSERT_TRUE(finished.wait(10000));
  ASSERT_EQ(2, finished.count());
  EXPECT_EQ(46U, finished.last().at(0).toULongLong());
  EXPECT_EQ(u"Collection scan cancelled."_s, finished.last().at(1).toString());
}

TEST_F(CollectionWatcherTest, ManualScanReportsUnchangedUnreadableAndUnavailableFiles) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"Collection"_s));
  const QString collection_path = temp_dir.filePath(u"Collection"_s);
  const QString filename = temp_dir.filePath(u"Collection/01.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  MakeReadable(filename);
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.FullScanAsync(48);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_TRUE(finished.last().at(1).toString().contains(u"tag changes found for 0 tracks"_s));

  WriteFile(filename, QByteArray("damaged FLAC"));
  ASSERT_FALSE(HasFatalFailure());
  watcher.FullScanAsync(49);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_TRUE(finished.last().at(1).toString().contains(u"1 files could not be read"_s));

  ASSERT_TRUE(QFile::remove(filename));
  ASSERT_TRUE(QDir().rmdir(collection_path));
  watcher.FullScanAsync(50);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_TRUE(finished.last().at(1).toString().startsWith(u"Cannot read folder"_s));
}

TEST_F(CollectionWatcherTest, MissingRootOnStartupKeepsCachedSongsAndRetriesUnchangedAlbums) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.filePath(u"Music"_s);
  const QString album = temp_dir.filePath(u"Music/Album"_s);
  const QString offline = temp_dir.filePath(u"Offline"_s);
  ASSERT_TRUE(QDir().mkpath(album));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, album + u"/01.flac"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, album + u"/02.flac"_s));
  backend_->AddDirectory(dir.path);
  ASSERT_EQ(2, ScanDirectoryToCollection(dir.path).new_or_updated);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());

  // One track was hidden by an earlier scan and is old enough to expire.
  const int hidden_id = songs.first().id();
  backend_->IncrementPlayCount(hidden_id);
  backend_->UpdateSongRating(hidden_id, 0.75F);
  {
    QSqlQuery query(database_->Connect());
    ASSERT_TRUE(query.exec(QStringLiteral("UPDATE %1 SET unavailable = 1, lastseen = 1 WHERE ROWID = %2").arg(QLatin1String(CollectionManager::kSongsTable)).arg(hidden_id)));
  }
  CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(dir.id);
  ASSERT_EQ(2, subdirs.count());
  // The database can return the child before the missing root.
  if (subdirs.first().path != album) subdirs.swapItemsAt(0, 1);
  ASSERT_EQ(album, subdirs.first().path);
  ASSERT_TRUE(QDir().rename(dir.path, offline));
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  watcher.AddDirectory(dir, subdirs);
  ASSERT_EQ(2, backend_->GetAllSongs().count());
  EXPECT_FALSE(backend_->GetSongById(songs.last().id()).unavailable());
  EXPECT_TRUE(backend_->GetSongById(hidden_id).unavailable());
  EXPECT_EQ(2, backend_->SubdirsInDirectory(dir.id).count());

  ASSERT_TRUE(QDir().rename(offline, dir.path));
  ASSERT_EQ(subdirs.first().mtime, QFileInfo(album).lastModified().toSecsSinceEpoch());
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RetryFailedScans"));
  EXPECT_EQ(2, backend_->GetAllSongs().count());
  EXPECT_EQ(2, AvailableSongs().count());
  const Song restored = backend_->GetSongById(hidden_id);
  EXPECT_EQ(hidden_id, restored.id());
  EXPECT_EQ(songs.first().playcount() + 1U, restored.playcount());
  EXPECT_FLOAT_EQ(0.75F, restored.rating());
}

TEST_F(CollectionWatcherTest, StartupRecoversHiddenSongsWithUnchangedOrMissingAlbumRows) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  const QString album = temp_dir.filePath(u"Album"_s);
  ASSERT_TRUE(QDir().mkdir(album));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, album + u"/track.flac"_s));
  backend_->AddDirectory(dir.path);
  ASSERT_EQ(1, ScanDirectoryToCollection(dir.path).new_or_updated);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.size());
  for (const bool missing_album : {false, true}) {
    backend_->MarkSongsUnavailable(songs);
    ASSERT_TRUE(AvailableSongs().isEmpty());
    if (missing_album) {
      CollectionSubdirectory removed;
      removed.directory_id = dir.id;
      removed.path = album;
      backend_->DeleteSubdirs({removed});
    }
    const auto subdirs = backend_->SubdirsInDirectory(dir.id);
    ASSERT_EQ(missing_album ? 1 : 2, subdirs.size());
    for (const auto &subdir : subdirs) ASSERT_EQ(subdir.mtime, QFileInfo(subdir.path).lastModified().toSecsSinceEpoch());
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    ConnectWatcherToBackend(&watcher);
    watcher.AddDirectory(dir, subdirs);
    EXPECT_EQ(1, AvailableSongs().size());
    ASSERT_EQ(1, backend_->GetAllSongs().size());
    EXPECT_EQ(songs.first().id(), backend_->GetAllSongs().first().id());
    EXPECT_EQ(2, backend_->SubdirsInDirectory(dir.id).size());
  }
}

TEST_F(CollectionWatcherTest, RootDisconnectedBetweenParentAndChildKeepsAlbum) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Music/Album"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"Music/Album/01.flac"_s)));
  backend_->AddDirectory(dir.path);
  ASSERT_EQ(1, ScanDirectoryToCollection(dir.path).new_or_updated);
  CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(dir.id);
  ASSERT_EQ(2, subdirs.count());
  if (subdirs.first().path != dir.path) subdirs.swapItemsAt(0, 1);
  subdirs.first().mtime = 0;

  // Disconnect just after the scanner has seen Album in its parent's listing.
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  bool disconnected = false;
  QObject::connect(&*task_manager_, &TaskManager::TasksChanged, &watcher, [&]() {
    for (const TaskManager::Task &task : task_manager_->GetTasks()) {
      if (!disconnected && task.progress == 1 && task.progress_max == 2) {
        disconnected = QDir(temp_dir.path()).rename(u"Music"_s, u"Offline"_s);
      }
    }
  });
  watcher.AddDirectory(dir, subdirs);
  ASSERT_TRUE(disconnected);
  EXPECT_EQ(1, AvailableSongs().count());
  EXPECT_EQ(2, backend_->SubdirsInDirectory(dir.id).count());
}

TEST_F(CollectionWatcherTest, FullScanDeletesOnlyConfirmedRemovalsWhenAnotherRootIsOffline) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const ScopedCollectionSetting delete_removed_songs(CollectionSettings::kMarkSongsUnavailable, false);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  CollectionDirectory dir;
  dir.id = 0;
  for (const QString &root : {u"Remote"_s, u"Local"_s}) {
    ++dir.id;
    dir.path = temp_dir.filePath(root);
    ASSERT_TRUE(QDir().mkpath(dir.path + u"/Album"_s));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, dir.path + u"/Album/01.flac"_s));
    MakeReadable(dir.path + u"/Album/01.flac"_s);
    backend_->AddDirectory(dir.path);
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
  }
  ASSERT_EQ(2, AvailableSongs().count());
  ASSERT_TRUE(QDir(temp_dir.path()).rename(u"Remote"_s, u"Offline"_s));
  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"Local/Album/01.flac"_s)));
  ASSERT_TRUE(QDir().rmdir(temp_dir.filePath(u"Local/Album"_s)));
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.FullScanAsync(51);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_TRUE(finished.last().at(1).toString().startsWith(u"Cannot read folder"_s));
  const SongList remaining = backend_->GetAllSongs();
  ASSERT_EQ(1, remaining.count());
  EXPECT_EQ(temp_dir.filePath(u"Remote/Album/01.flac"_s), remaining.first().url().toLocalFile());
  EXPECT_FALSE(remaining.first().unavailable());
  EXPECT_EQ(2, backend_->SubdirsInDirectory(1).count());
  EXPECT_EQ(1, backend_->SubdirsInDirectory(2).count());

  // A selected-song rescan enters the child directly while the root is still offline.
  watcher.RescanSongsAsync(remaining, 53);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_TRUE(finished.last().at(1).toString().startsWith(u"Cannot read folder"_s));
  EXPECT_EQ(1, AvailableSongs().count());
}

#ifdef Q_OS_UNIX
TEST_F(CollectionWatcherTest, NewUnreadableAlbumIsRetriedAfterRestart) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  const QString album = temp_dir.filePath(u"Album"_s);
  ASSERT_TRUE(QDir().mkdir(album));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, album + u"/01.flac"_s));
  backend_->AddDirectory(dir.path);
  {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    ConnectWatcherToBackend(&watcher);
    const auto original = QFile::permissions(album);
    ASSERT_TRUE(QFile::setPermissions(album, QFile::ExeOwner));
    const bool readable = QFileInfo(album).isReadable();
    watcher.AddDirectory(dir, {});
    ASSERT_TRUE(QFile::setPermissions(album, original));
    if (readable) GTEST_SKIP() << "The directory can still be read";
    ASSERT_TRUE(AvailableSongs().isEmpty());
  }
  const auto subdirs = backend_->SubdirsInDirectory(dir.id);
  ASSERT_EQ(2, subdirs.size());
  CollectionWatcher restarted(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&restarted);
  restarted.AddDirectory(dir, subdirs);
  EXPECT_EQ(1, AvailableSongs().size());
}

TEST_F(CollectionWatcherTest, BrokenAlbumLinkKeepsTracksUntilLinkIsActuallyRemoved) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.filePath(u"Music"_s);
  const QString album = temp_dir.filePath(u"Share"_s);
  const QString link = dir.path + u"/Album"_s;
  ASSERT_TRUE(QDir().mkdir(dir.path));
  ASSERT_TRUE(QDir().mkdir(album));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, album + u"/01.flac"_s));
  ASSERT_TRUE(QFile::link(album, link));
  backend_->AddDirectory(dir.path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  watcher.AddDirectory(dir, {});
  ASSERT_EQ(1, AvailableSongs().size());
  ASSERT_TRUE(QDir().rename(album, temp_dir.filePath(u"Offline"_s)));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FullScanNow"));
  EXPECT_EQ(1, AvailableSongs().size());
  ASSERT_TRUE(QFile::remove(link));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FullScanNow"));
  EXPECT_TRUE(AvailableSongs().isEmpty());
}

TEST_F(CollectionWatcherTest, UnreadableAlbumKeepsItsSongsWhileAnEmptyAlbumLosesThem) {
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString album = temp_dir.filePath(u"Album"_s);
  const QString empty = temp_dir.filePath(u"Empty"_s);
  for (const QString &path : {album, empty}) {
    ASSERT_TRUE(QDir().mkdir(path));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, path + u"/01.flac"_s));
  }
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(2, AvailableSongs().count());
  ASSERT_TRUE(QFile::remove(empty + u"/01.flac"_s));
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  const QFile::Permissions original = QFile::permissions(album);
  ASSERT_TRUE(QFile::setPermissions(album, QFile::ExeOwner));
  const bool readable = QFileInfo(album).isReadable();
  watcher.FullScanAsync(52);
  const bool completed = finished.wait(10000);
  ASSERT_TRUE(QFile::setPermissions(album, original));
  if (readable) GTEST_SKIP() << "The directory can still be read, the test is probably running as root";
  ASSERT_TRUE(completed);
  EXPECT_TRUE(finished.last().at(1).toString().startsWith(u"Access denied"_s));
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(song.url().toLocalFile() == empty + u"/01.flac"_s, song.unavailable());
  }
  QSignalSpy access(&watcher, &CollectionWatcher::ScanAccessChanged);
  QSignalSpy seen(&watcher, &CollectionWatcher::UpdateLastSeen);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RetryFailedScans"));
  ASSERT_EQ(1, access.count());
  EXPECT_TRUE(access.last().first().toString().isEmpty());
  EXPECT_TRUE(seen.isEmpty());  // Only the failed album was checked.
  EXPECT_EQ(1, AvailableSongs().size());
}
#endif

// A CUE sheet with several FILE sections, which is not named after the media files, gives each media file only its own songs.
TEST_F(CollectionWatcherTest, CueSheetWithSeveralMediaFiles) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;

  const SongList songs = ScanDirectory(temp_dir.path());

  QMap<QString, QStringList> titles_by_file;
  for (const Song &song : songs) {
    EXPECT_EQ(temp_dir.filePath(u"Album.cue"_s), song.cue_path());
    titles_by_file[song.url().toLocalFile()] << song.title();
  }

  ASSERT_EQ(2, titles_by_file.count());
  QStringList cd1_titles = titles_by_file.value(temp_dir.filePath(u"CD1.mp3"_s));
  cd1_titles.sort();
  EXPECT_EQ(QStringList() << u"First"_s << u"Second"_s, cd1_titles);
  EXPECT_EQ(QStringList() << u"Third"_s, titles_by_file.value(temp_dir.filePath(u"CD2.mp3"_s)));

}

// Files can't be made unreadable with permissions on Windows.
#ifndef Q_OS_WIN
// A CUE sheet which can't be read makes the CUE songs unavailable, and the media files are used as songs for the whole media files.
// When it can be read again, the CUE songs are restored, and the songs for the whole media files are not used anymore.
TEST_F(CollectionWatcherTest, UnreadableCueSheetUsesMediaFilesUntilReadable) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  int unavailable = 0;
  ASSERT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs(&unavailable));
  QList<int> cue_song_ids;
  const SongList cue_songs = backend_->GetAllSongs();
  for (const Song &song : cue_songs) cue_song_ids << song.id();
  std::sort(cue_song_ids.begin(), cue_song_ids.end());

  // Make the CUE sheet unreadable.
  const QFile::Permissions permissions = QFile::permissions(cue_filename);
  ASSERT_TRUE(QFile::setPermissions(cue_filename, QFile::Permissions()));
  {
    QFile cue_file(cue_filename);
    if (cue_file.open(QIODevice::ReadOnly)) {
      QFile::setPermissions(cue_filename, permissions);
      GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
    }
  }

  ScanDirectoryToCollection(temp_dir.path());

  // The media files are songs for the whole media files, with the title from their tags.
  const QStringList songs_while_unreadable = AvailableSongs(&unavailable);
  ASSERT_TRUE(QFile::setPermissions(cue_filename, permissions));
  ASSERT_EQ(2, songs_while_unreadable.count());
  for (const QString &song : songs_while_unreadable) {
    EXPECT_TRUE(song.endsWith(u'|')) << song.toStdString();
  }

  // Scanning again while it's unreadable doesn't change anything.
  ASSERT_TRUE(QFile::setPermissions(cue_filename, QFile::Permissions()));
  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  ASSERT_TRUE(QFile::setPermissions(cue_filename, permissions));
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

  // The CUE sheet can be read again.
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs(&unavailable));

  // The CUE songs are restored, not added again, when unavailable songs are kept.
  if (unavailable > 0) {
    QList<int> restored_ids;
    const SongList all_songs = backend_->GetAllSongs();
    for (const Song &song : all_songs) {
      if (song.has_cue() && !song.unavailable()) restored_ids << song.id();
    }
    std::sort(restored_ids.begin(), restored_ids.end());
    EXPECT_EQ(cue_song_ids, restored_ids);
  }

  // Scanning again doesn't change anything.
  const ScanResult final_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, final_scan.new_or_updated);
  EXPECT_EQ(0, final_scan.deleted);
  EXPECT_EQ(0, final_scan.unavailable);
  EXPECT_EQ(0, final_scan.touched);
  EXPECT_EQ(0, final_scan.readded);

}
#endif  // Q_OS_WIN

// Regression test: when the CUE sheet was deleted after it was unreadable and readable again, the CUE song became the song for the whole media file, which conflicted with the unavailable song for the whole media file.
TEST_F(CollectionWatcherTest, DeletedCueSheetAfterUnreadableReusesWholeFileSong) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cue_filename);
  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());

  ASSERT_TRUE(QFile::remove(cue_filename));
  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  ASSERT_EQ(2, songs.count());
  for (const QString &song : songs) {
    EXPECT_TRUE(song.endsWith(u'|')) << song.toStdString();
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// When the CUE sheet of the songs can't be read, but another CUE sheet has songs for the media file, that's used instead of the song for the whole media file.
TEST_F(CollectionWatcherTest, UnreadableCueSheetWithReplacementUsesReplacement) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString replacement_cue_filename = temp_dir.filePath(u"Replacement.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());

  QByteArray cue;
  cue += "FILE \"CD1.mp3\" MP3\n";
  cue += "  TRACK 01 AUDIO\n";
  cue += "    TITLE \"Replacement\"\n";
  cue += "    INDEX 01 00:00:00\n";
  WriteFile(replacement_cue_filename, cue);
  if (HasFatalFailure()) return;
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";

  ScanDirectoryToCollection(temp_dir.path());
  const QStringList songs = AvailableSongs();
  MakeReadable(cue_filename);

  // CD1 uses the replacement CUE sheet, CD2 uses the song for the whole media file.
  ASSERT_EQ(2, songs.count());
  EXPECT_TRUE(songs.contains(u"Replacement|"_s + replacement_cue_filename)) << songs.join(u", "_s).toStdString();

}

// Regression test: a CUE sheet without tracks for a media file used to claim it, so the tracks of another CUE sheet for the media file were not used.
TEST_F(CollectionWatcherTest, CueSheetWithoutTracksDoesNotClaimMediaFile) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  // Sorted before Album.cue.
  WriteFile(temp_dir.filePath(u"0-empty.cue"_s), "FILE \"CD1.mp3\" MP3\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs());

}

// Regression test: while the CUE sheet can't be read, an added LRC file for the song for the whole media file used to be ignored.
TEST_F(CollectionWatcherTest, UnreadableCueSheetDetectsAddedLrcFile) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());

  WriteFile(temp_dir.filePath(u"CD1.lrc"_s), "[00:00.00]Lyrics\n");
  if (HasFatalFailure()) return;
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cue_filename);

  bool found = false;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (!song.unavailable() && !song.has_cue() && song.url().toLocalFile().endsWith(u"/CD1.mp3"_s)) {
      found = true;
      EXPECT_NE(0, song.lrc_mtime());
    }
  }
  EXPECT_TRUE(found);

}

// Regression test: after a CUE sheet newer than the media file lost its tracks, the song for the whole media file was considered changed on every scan, since the mtime of the CUE sheet was still used.
TEST_F(CollectionWatcherTest, CueSheetWithoutTracksAnymoreIsNotRescanned) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());

  WriteFile(cue_filename, "TITLE \"Album\"\n");
  if (HasFatalFailure()) return;
  SetModificationTime(cue_filename, QDateTime::currentDateTime().addSecs(3600));
  if (HasFatalFailure()) return;
  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(2, AvailableSongs().count());

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: when the media files were restored without the CUE sheet, the unavailable CUE songs were restored instead of using the songs for the whole media files.
TEST_F(CollectionWatcherTest, MediaFilesRestoredWithoutCueSheetUseWholeFileSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QTemporaryDir moved_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(moved_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  // The CUE songs have the mtime of the media files then, so the restored media files are not considered changed.
  SetModificationTime(cue_filename, QFileInfo(temp_dir.filePath(u"CD1.mp3"_s)).lastModified().addSecs(-3600));
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());

  const QStringList filenames = QStringList() << u"CD1.mp3"_s << u"CD2.mp3"_s << u"Album.cue"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::rename(temp_dir.filePath(filename), moved_dir.filePath(filename)));
  }
  ScanDirectoryToCollection(temp_dir.path());
  int unavailable = 0;
  ASSERT_EQ(0, AvailableSongs(&unavailable).count());
  if (unavailable == 0) GTEST_SKIP() << "Unavailable songs are deleted";

  // Restore the media files without the CUE sheet.
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"CD1.mp3"_s), temp_dir.filePath(u"CD1.mp3"_s)));
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"CD2.mp3"_s), temp_dir.filePath(u"CD2.mp3"_s)));
  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  ASSERT_EQ(2, songs.count());
  for (const QString &song : songs) {
    EXPECT_TRUE(song.endsWith(u'|')) << song.toStdString();
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: when the song for the whole media file, used while the CUE sheet can't be read, could no longer be read, it was kept available.
TEST_F(CollectionWatcherTest, UnreadableCueSheetRetiresUnreadableWholeFileSong) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString cd1_filename = temp_dir.filePath(u"CD1.mp3"_s);

  ScanDirectoryToCollection(temp_dir.path());
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(2, AvailableSongs().count());

  // Change the media file so it's read again, and make it unreadable.
  SetModificationTime(cd1_filename, QDateTime::currentDateTime().addSecs(3600));
  if (HasFatalFailure()) return;
  ASSERT_TRUE(MakeUnreadable(cd1_filename));
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cd1_filename);
  MakeReadable(cue_filename);

  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.url().toLocalFile() == cd1_filename) {
      EXPECT_TRUE(song.unavailable()) << song.title().toStdString() << " " << song.cue_path().toStdString();
    }
  }
  EXPECT_EQ(1, AvailableSongs().count());

}

// Regression test: after switching to another CUE sheet while the CUE sheet couldn't be read, and back when it could be read again, only some of the songs of the CUE sheet were restored, together with the song of the other CUE sheet.
TEST_F(CollectionWatcherTest, CueSheetReadableAgainAfterReplacementRestoresAllSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString replacement_cue_filename = temp_dir.filePath(u"Replacement.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  const QStringList album_songs = QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename;
  ASSERT_EQ(album_songs, AvailableSongs());
  QList<int> album_song_ids;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) album_song_ids << song.id();
  std::sort(album_song_ids.begin(), album_song_ids.end());

  // Album.cue can't be read, CD1 uses Replacement.cue.
  QByteArray cue;
  cue += "FILE \"CD1.mp3\" MP3\n";
  cue += "  TRACK 01 AUDIO\n";
  cue += "    TITLE \"Replacement\"\n";
  cue += "    INDEX 01 00:00:00\n";
  WriteFile(replacement_cue_filename, cue);
  if (HasFatalFailure()) return;
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cue_filename);
  int unavailable = 0;
  const QStringList songs_while_unreadable = AvailableSongs(&unavailable);
  ASSERT_TRUE(songs_while_unreadable.contains(u"Replacement|"_s + replacement_cue_filename)) << songs_while_unreadable.join(u", "_s).toStdString();

  // Album.cue can be read again, and is used before Replacement.cue since it's sorted first.
  ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(album_songs, AvailableSongs(&unavailable));

  // The songs keep their IDs, when unavailable songs are kept.
  if (unavailable > 0) {
    QList<int> restored_ids;
    const SongList all_songs = backend_->GetAllSongs();
    for (const Song &song : all_songs) {
      if (!song.unavailable()) restored_ids << song.id();
    }
    std::sort(restored_ids.begin(), restored_ids.end());
    EXPECT_EQ(album_song_ids, restored_ids);
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: a CUE sheet named after the media file with an uppercase suffix was not preferred over another CUE sheet sorted before it.
TEST_F(CollectionWatcherTest, CueSheetNamedAfterMediaFileWithUppercaseSuffixIsPreferred) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"CD1.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"CD1.mp3"_s));
  WriteFile(temp_dir.filePath(u"0-album.cue"_s), "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Other\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  const QString named_cue_filename = temp_dir.filePath(u"CD1.CUE"_s);
  WriteFile(named_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Named\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"Named|"_s + named_cue_filename, AvailableSongs());

}

// Regression test: when the media files were restored with a renamed CUE sheet, the unavailable CUE songs were not reused, so the songs were added again without their statistics.
TEST_F(CollectionWatcherTest, MediaFilesRestoredWithRenamedCueSheetReuseSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QTemporaryDir moved_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(moved_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());
  QList<int> song_ids;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) song_ids << song.id();
  std::sort(song_ids.begin(), song_ids.end());

  const QStringList filenames = QStringList() << u"CD1.mp3"_s << u"CD2.mp3"_s << u"Album.cue"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::rename(temp_dir.filePath(filename), moved_dir.filePath(filename)));
  }
  ScanDirectoryToCollection(temp_dir.path());
  int unavailable = 0;
  ASSERT_EQ(0, AvailableSongs(&unavailable).count());
  if (unavailable == 0) GTEST_SKIP() << "Unavailable songs are deleted";

  // Restore the media files with the CUE sheet renamed.
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"CD1.mp3"_s), temp_dir.filePath(u"CD1.mp3"_s)));
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"CD2.mp3"_s), temp_dir.filePath(u"CD2.mp3"_s)));
  const QString renamed_cue_filename = temp_dir.filePath(u"Renamed.cue"_s);
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"Album.cue"_s), renamed_cue_filename));
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + renamed_cue_filename << u"Second|"_s + renamed_cue_filename << u"Third|"_s + renamed_cue_filename, AvailableSongs(&unavailable));
  EXPECT_EQ(0, unavailable);
  QList<int> restored_ids;
  const SongList restored_songs = backend_->GetAllSongs();
  for (const Song &song : restored_songs) restored_ids << song.id();
  std::sort(restored_ids.begin(), restored_ids.end());
  EXPECT_EQ(song_ids, restored_ids);

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: a CUE sheet named after the media file with a different Unicode normalization form was not preferred over another CUE sheet sorted before it.
TEST_F(CollectionWatcherTest, CueSheetNamedAfterMediaFileWithOtherNormalizationIsPreferred) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString media_name = u"Caf\u00e9.mp3"_s;
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(media_name)));
  MakeReadable(temp_dir.filePath(media_name));
  const QByteArray file_line = "FILE \"" + media_name.toUtf8() + "\" MP3\n";
  WriteFile(temp_dir.filePath(u"0-album.cue"_s), file_line + "  TRACK 01 AUDIO\n    TITLE \"Other\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  // The CUE sheet is named in the decomposed form.
  const QString named_cue_filename = temp_dir.filePath(QString(media_name + u".cue"_s).normalized(QString::NormalizationForm_D));
  WriteFile(named_cue_filename, file_line + "  TRACK 01 AUDIO\n    TITLE \"Named\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  if (QDir(temp_dir.path()).entryList(QStringList() << u"*.cue"_s, QDir::Files).count() != 2) GTEST_SKIP() << "The filesystem normalizes the filenames";
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_TRUE(songs.first().startsWith(u"Named|"_s)) << songs.first().toStdString();

}

// Regression test: when the media files were restored unchanged after a replacement CUE sheet was used for some of the songs, only the songs kept for the CUE sheet were restored, not all songs of the CUE sheet.
TEST_F(CollectionWatcherTest, MediaFilesRestoredAfterReplacementRestoreAllCueSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QTemporaryDir moved_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(moved_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString replacement_cue_filename = temp_dir.filePath(u"Replacement.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  const QStringList album_songs = QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename;
  ASSERT_EQ(album_songs, AvailableSongs());
  QList<int> song_ids;
  int first_song_id = -1;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    song_ids << song.id();
    if (song.title() == u"First"_s) first_song_id = song.id();
  }
  std::sort(song_ids.begin(), song_ids.end());
  ASSERT_NE(-1, first_song_id);
  backend_->IncrementPlayCount(first_song_id);

  // Album.cue can't be read, CD1 uses Replacement.cue, which reuses the first song of Album.cue.
  WriteFile(replacement_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Replacement\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());

  // The media files are removed.
  const QStringList filenames = QStringList() << u"CD1.mp3"_s << u"CD2.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::rename(temp_dir.filePath(filename), moved_dir.filePath(filename)));
  }
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cue_filename);
  int unavailable = 0;
  ASSERT_EQ(0, AvailableSongs(&unavailable).count());
  if (unavailable == 0) GTEST_SKIP() << "Unavailable songs are deleted";

  // The media files are restored unchanged, Album.cue can be read again, and Replacement.cue is removed.
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::rename(moved_dir.filePath(filename), temp_dir.filePath(filename)));
  }
  ASSERT_TRUE(QFile::remove(replacement_cue_filename));
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(album_songs, AvailableSongs());

  // The songs keep their IDs and statistics.
  QList<int> restored_ids;
  const SongList restored_songs = backend_->GetAllSongs();
  for (const Song &song : restored_songs) {
    if (song.unavailable()) continue;
    restored_ids << song.id();
    if (song.title() == u"First"_s) {
      EXPECT_EQ(first_song_id, song.id());
      EXPECT_EQ(1, song.playcount());
    }
  }
  std::sort(restored_ids.begin(), restored_ids.end());
  EXPECT_EQ(song_ids, restored_ids);

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: when the CUE sheet was renamed to another Unicode normalization form, the old path was kept, since the normalized paths were compared.
TEST_F(CollectionWatcherTest, CueSheetRenamedToOtherNormalizationStoresNewPath) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  const QString composed_cue_filename = temp_dir.filePath(u"Caf\u00e9.cue"_s);
  const QString decomposed_cue_filename = temp_dir.filePath(QString(u"Caf\u00e9.cue"_s).normalized(QString::NormalizationForm_D));
  ASSERT_TRUE(QFile::rename(temp_dir.filePath(u"Album.cue"_s), composed_cue_filename));
  // The media files are newer than the CUE sheet, so the songs have the mtime of the media files.
  SetModificationTime(composed_cue_filename, QFileInfo(temp_dir.filePath(u"CD1.mp3"_s)).lastModified().addSecs(-3600));
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(QStringList() << u"First|"_s + composed_cue_filename << u"Second|"_s + composed_cue_filename << u"Third|"_s + composed_cue_filename, AvailableSongs());

  // On filesystems which don't distinguish Unicode normalization forms, the decomposed name refers to the same file.
  if (QFile::exists(decomposed_cue_filename)) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ASSERT_TRUE(QFile::rename(composed_cue_filename, decomposed_cue_filename));
  if (QFile::exists(composed_cue_filename)) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + decomposed_cue_filename << u"Second|"_s + decomposed_cue_filename << u"Third|"_s + decomposed_cue_filename, AvailableSongs());

}

// Regression test: on case-insensitive filesystems, a CUE sheet named after the media file in another case was not preferred over another CUE sheet sorted before it.
// On case-sensitive filesystems the names are different, so the CUE sheet sorted first is used.
TEST_F(CollectionWatcherTest, CueSheetNamedAfterMediaFileInOtherCase) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"CD1.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"CD1.mp3"_s));
  const QString other_cue_filename = temp_dir.filePath(u"0-album.cue"_s);
  WriteFile(other_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Other\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  const QString named_cue_filename = temp_dir.filePath(u"cd1.cue"_s);
  WriteFile(named_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Named\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  const bool case_insensitive = QFile::exists(temp_dir.filePath(u"CD1.cue"_s));
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  ASSERT_EQ(1, songs.count());
  if (case_insensitive) {
    EXPECT_TRUE(songs.first().startsWith(u"Named|"_s)) << songs.first().toStdString();
  }
  else {
    EXPECT_EQ(u"Other|"_s + other_cue_filename, songs.first());
  }

}

// Regression test: on case-insensitive filesystems, a CUE sheet with a FILE line in another case than the media file was not associated with it.
// On case-sensitive filesystems, the FILE line refers to another file, which doesn't exist.
TEST_F(CollectionWatcherTest, CueSheetFileLineInOtherCase) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString media_filename = temp_dir.filePath(u"CD1.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, media_filename));
  MakeReadable(media_filename);
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  WriteFile(cue_filename, "FILE \"cd1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:01:00\n");
  if (HasFatalFailure()) return;
  const bool case_insensitive = QFile::exists(temp_dir.filePath(u"cd1.mp3"_s));
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  if (case_insensitive) {
    EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename, songs);
    // The songs have the name of the media file on disk.
    const SongList all_songs = backend_->GetAllSongs();
    for (const Song &song : all_songs) {
      EXPECT_EQ(QUrl::fromLocalFile(media_filename), song.url());
    }
    const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
    EXPECT_EQ(0, unchanged_scan.new_or_updated);
    EXPECT_EQ(0, unchanged_scan.deleted);
    EXPECT_EQ(0, unchanged_scan.unavailable);
    EXPECT_EQ(0, unchanged_scan.touched);
    EXPECT_EQ(0, unchanged_scan.readded);
  }
  else {
    ASSERT_EQ(1, songs.count());
    EXPECT_TRUE(songs.first().endsWith(u'|')) << songs.first().toStdString();
  }

}

// Regression test: when the CUE sheet was renamed while it couldn't be read, only the song for the whole media file was reused, so the other CUE songs were added again without their statistics.
TEST_F(CollectionWatcherTest, CueSheetRenamedWhileUnreadableReusesSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString renamed_cue_filename = temp_dir.filePath(u"Renamed.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());
  QList<int> song_ids;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) song_ids << song.id();
  std::sort(song_ids.begin(), song_ids.end());

  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());
  int unavailable = 0;
  const QStringList songs_while_unreadable = AvailableSongs(&unavailable);
  if (unavailable == 0) {
    MakeReadable(cue_filename);
    GTEST_SKIP() << "Unavailable songs are deleted";
  }
  ASSERT_EQ(2, songs_while_unreadable.count());

  ASSERT_TRUE(QFile::rename(cue_filename, renamed_cue_filename));
  MakeReadable(renamed_cue_filename);
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + renamed_cue_filename << u"Second|"_s + renamed_cue_filename << u"Third|"_s + renamed_cue_filename, AvailableSongs());
  QList<int> restored_ids;
  const SongList all_songs = backend_->GetAllSongs();
  for (const Song &song : all_songs) {
    if (!song.unavailable()) restored_ids << song.id();
  }
  std::sort(restored_ids.begin(), restored_ids.end());
  EXPECT_EQ(song_ids, restored_ids);

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: two CUE sheets whose names only differ in Unicode normalization form were treated as the same CUE sheet, so the songs of one were used for the media file of the other.
TEST_F(CollectionWatcherTest, CueSheetsWithNamesInDifferentNormalizationFormsAreDifferent) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  for (const QString &filename : QStringList{u"CD1.mp3"_s, u"CD2.mp3"_s}) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    MakeReadable(temp_dir.filePath(filename));
  }
  const QString composed_cue_filename = temp_dir.filePath(u"Caf\u00e9.cue"_s);
  const QString decomposed_cue_filename = temp_dir.filePath(QString(u"Caf\u00e9.cue"_s).normalized(QString::NormalizationForm_D));
  WriteFile(composed_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Composed\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  if (QFile::exists(decomposed_cue_filename)) GTEST_SKIP() << "The filesystem normalizes the filenames";
  WriteFile(decomposed_cue_filename, "FILE \"CD2.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Decomposed\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  QStringList expected_songs = QStringList() << u"Composed|"_s + composed_cue_filename << u"Decomposed|"_s + decomposed_cue_filename;
  expected_songs.sort();
  EXPECT_EQ(expected_songs, AvailableSongs());

}

// Regression test: two media files whose names only differ in Unicode normalization form were treated as the same media file, so the CUE songs of one were also added for the other.
TEST_F(CollectionWatcherTest, MediaFilesWithNamesInDifferentNormalizationFormsAreDifferent) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString composed_media_name = u"Caf\u00e9.mp3"_s;
  const QString decomposed_media_name = composed_media_name.normalized(QString::NormalizationForm_D);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(composed_media_name)));
  MakeReadable(temp_dir.filePath(composed_media_name));
  if (QFile::exists(temp_dir.filePath(decomposed_media_name))) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(decomposed_media_name)));
  MakeReadable(temp_dir.filePath(decomposed_media_name));
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  WriteFile(cue_filename, "FILE \"" + composed_media_name.toUtf8() + "\" MP3\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:01:00\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  int cue_songs = 0;
  int file_songs = 0;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.has_cue()) {
      ++cue_songs;
      EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(composed_media_name)), song.url());
    }
    else {
      ++file_songs;
      EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(decomposed_media_name)), song.url());
    }
  }
  EXPECT_EQ(2, cue_songs);
  EXPECT_EQ(1, file_songs);

  // Scanning again doesn't mix the songs of the two media files.
  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);
  EXPECT_EQ(3, AvailableSongs().count());

}

// Regression test: on case-sensitive filesystems, another CUE sheet named after the media file in another case made a CUE sheet in another case preferred.
TEST_F(CollectionWatcherTest, CueSheetInOtherCaseIsNotPreferredBecauseOfAnotherFile) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"CD1.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"CD1.mp3"_s));
  const QString other_cue_filename = temp_dir.filePath(u"0-album.cue"_s);
  WriteFile(other_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Other\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  WriteFile(temp_dir.filePath(u"cd1.cue"_s), "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Lowercase\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  if (QFile::exists(temp_dir.filePath(u"CD1.cue"_s))) GTEST_SKIP() << "The filesystem is case-insensitive";
  // A separate CUE sheet named after the media file, without tracks.
  WriteFile(temp_dir.filePath(u"CD1.cue"_s), "TITLE \"Empty\"\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"Other|"_s + other_cue_filename, AvailableSongs());

}

// When a CUE sheet is added, the CUE songs are added as new songs, the song for the whole media file is not used for them, and is marked unavailable or deleted.
TEST_F(CollectionWatcherTest, CueSheetAddedAddsCueSongsAsNewSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  QFile cue_file(cue_filename);
  ASSERT_TRUE(cue_file.open(QIODevice::ReadOnly));
  const QByteArray cue = cue_file.readAll();
  cue_file.close();
  ASSERT_TRUE(QFile::remove(cue_filename));
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  QSet<int> file_song_ids;
  const SongList file_songs = backend_->GetAllSongs();
  ASSERT_EQ(2, file_songs.count());
  for (const Song &song : file_songs) {
    ASSERT_FALSE(song.has_cue());
    file_song_ids.insert(song.id());
    backend_->IncrementPlayCount(song.id());
  }

  // An album cover in the directory, added before the CUE sheet, so the songs for the whole media files are not rescanned for it first.
  const QString cover_filename = temp_dir.filePath(u"cover.png"_s);
  QImage cover(16, 16, QImage::Format_RGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename, "PNG"));

  WriteFile(cue_filename, cue);
  if (HasFatalFailure()) return;
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs());
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.has_cue()) {
      EXPECT_FALSE(file_song_ids.contains(song.id())) << song.title().toStdString();
      EXPECT_EQ(0, song.playcount()) << song.title().toStdString();
      // The new CUE songs have the album cover of the directory.
      EXPECT_EQ(QUrl::fromLocalFile(cover_filename), song.art_automatic()) << song.title().toStdString();
      EXPECT_NE(0, song.art_automatic_mtime()) << song.title().toStdString();
    }
    else {
      EXPECT_TRUE(song.unavailable());
      EXPECT_EQ(1, song.playcount());
    }
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// When a CUE sheet is deleted, the media file is added as a new song, the CUE songs are not used for it, and are marked unavailable or deleted.
TEST_F(CollectionWatcherTest, CueSheetDeletedAddsMediaFileAsNewSong) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  QSet<int> cue_song_ids;
  const SongList cue_songs = backend_->GetAllSongs();
  ASSERT_EQ(3, cue_songs.count());
  for (const Song &song : cue_songs) {
    ASSERT_TRUE(song.has_cue());
    cue_song_ids.insert(song.id());
    backend_->IncrementPlayCount(song.id());
  }

  ASSERT_TRUE(QFile::remove(cue_filename));
  ScanDirectoryToCollection(temp_dir.path());

  const QStringList available_songs = AvailableSongs();
  ASSERT_EQ(2, available_songs.count());
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.has_cue()) {
      EXPECT_TRUE(song.unavailable()) << song.title().toStdString();
      EXPECT_EQ(1, song.playcount()) << song.title().toStdString();
    }
    else {
      EXPECT_FALSE(song.unavailable());
      EXPECT_FALSE(cue_song_ids.contains(song.id()));
      EXPECT_EQ(0, song.playcount());
    }
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: on filesystems which don't distinguish the case or Unicode normalization form, an absolute FILE line with a directory in another spelling was not associated with the media file.
TEST_F(CollectionWatcherTest, CueSheetAbsoluteFileLineWithDirectoryInOtherSpelling) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString directory_name = u"Caf\u00e9"_s;
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(directory_name));
  const QString album_path = temp_dir.filePath(directory_name);
  // The directory in the FILE line in decomposed form and uppercase.
  const QString other_album_path = temp_dir.filePath(directory_name.normalized(QString::NormalizationForm_D).toUpper());
  if (!QFileInfo::exists(other_album_path)) GTEST_SKIP() << "The filesystem distinguishes the case and Unicode normalization form";

  const QString media_filename = album_path + u"/CD1.mp3"_s;
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, media_filename));
  MakeReadable(media_filename);
  const QString cue_filename = album_path + u"/Album.cue"_s;
  WriteFile(cue_filename, "FILE \"" + (other_album_path + u"/CD1.mp3"_s).toUtf8() + "\" MP3\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:01:00\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(album_path);

  ScanDirectoryToCollection(album_path);

  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename, AvailableSongs());
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    EXPECT_EQ(QUrl::fromLocalFile(media_filename), song.url());
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(album_path);
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: after deleting one of two media files whose names only differ in Unicode normalization form, its songs were used for the other media file, and were never marked unavailable or deleted.
TEST_F(CollectionWatcherTest, DeletedMediaFileWithNameInOtherNormalizationFormIsDeleted) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString composed_filename = temp_dir.filePath(u"Caf\u00e9.mp3"_s);
  const QString decomposed_filename = temp_dir.filePath(QString(u"Caf\u00e9.mp3"_s).normalized(QString::NormalizationForm_D));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, composed_filename));
  MakeReadable(composed_filename);
  if (QFile::exists(decomposed_filename)) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, decomposed_filename));
  MakeReadable(decomposed_filename);
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(2, AvailableSongs().count());

  ASSERT_TRUE(QFile::remove(decomposed_filename));
  ScanDirectoryToCollection(temp_dir.path());

  const SongList songs = backend_->GetAllSongs();
  int available = 0;
  for (const Song &song : songs) {
    if (song.unavailable()) {
      EXPECT_EQ(QUrl::fromLocalFile(decomposed_filename), song.url());
    }
    else {
      ++available;
      EXPECT_EQ(QUrl::fromLocalFile(composed_filename), song.url());
    }
  }
  EXPECT_EQ(1, available);

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: on case-insensitive filesystems, a collection directory added with another case than on disk lost its CUE songs, since the media files of the CUE sheets used the spelling on disk.
TEST_F(CollectionWatcherTest, CollectionDirectoryInOtherCaseUsesCueSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"Album"_s));
  const QString other_case_path = temp_dir.filePath(u"album"_s);
  if (!QFileInfo::exists(other_case_path)) GTEST_SKIP() << "The filesystem is case-sensitive";

  QTemporaryDir album_dir(temp_dir.filePath(u"Album/XXXXXX"_s));
  ASSERT_TRUE(album_dir.isValid());
  CreateAlbumWithCueSheet(album_dir);
  if (HasFatalFailure()) return;
  // The collection directory with the other case.
  const QString collection_path = other_case_path + u'/' + QFileInfo(album_dir.path()).fileName();
  backend_->AddDirectory(collection_path);

  ScanDirectoryToCollection(collection_path);

  const QString cue_filename = collection_path + u"/Album.cue"_s;
  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs());
  // The songs have the spelling of the collection directory, like the media files scanned.
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    EXPECT_TRUE(song.url().toLocalFile().startsWith(collection_path + u'/')) << song.url().toLocalFile().toStdString();
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: the songs of two directories whose names only differ in Unicode normalization form were mixed, so the song of the other directory was marked unavailable or deleted.
TEST_F(CollectionWatcherTest, DirectoriesWithNamesInDifferentNormalizationFormsAreDifferent) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString composed_name = u"Caf\u00e9"_s;
  const QString decomposed_name = composed_name.normalized(QString::NormalizationForm_D);
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(composed_name));
  if (QFileInfo::exists(temp_dir.filePath(decomposed_name))) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(decomposed_name));
  for (const QString &directory_name : QStringList{composed_name, decomposed_name}) {
    const QString filename = temp_dir.filePath(directory_name + u"/track.mp3"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    MakeReadable(filename);
  }
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(2, AvailableSongs().count());

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);
  EXPECT_EQ(2, AvailableSongs().count());

}

// Regression test: on filesystems which don't distinguish the Unicode normalization form, the songs of a directory scanned with a parent directory in another normalization form were not used, so they were added again.
TEST_F(CollectionWatcherTest, DirectoryWithParentInOtherNormalizationFormKeepsSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString composed_name = u"Caf\u00e9"_s;
  const QString decomposed_name = composed_name.normalized(QString::NormalizationForm_D);
  ASSERT_TRUE(QDir(temp_dir.path()).mkpath(composed_name + u"/Album"_s));
  const QString composed_path = temp_dir.filePath(composed_name + u"/Album"_s);
  const QString decomposed_path = temp_dir.filePath(decomposed_name + u"/Album"_s);
  if (!QFileInfo::exists(decomposed_path)) GTEST_SKIP() << "The filesystem distinguishes the Unicode normalization form";
  const QString filename = composed_path + u"/track.mp3"_s;
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  MakeReadable(filename);
  backend_->AddDirectory(composed_path);

  ScanDirectoryToCollection(composed_path);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  const int song_id = songs.first().id();

  // The same directory, with the parent directory in the decomposed form.
  const ScanResult scan = ScanDirectoryToCollection(decomposed_path);
  EXPECT_EQ(0, scan.new_or_updated);
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  const SongList songs_after_scan = backend_->GetAllSongs();
  ASSERT_EQ(1, songs_after_scan.count());
  EXPECT_EQ(song_id, songs_after_scan.first().id());
  EXPECT_FALSE(songs_after_scan.first().unavailable());

}

TEST_F(CollectionWatcherTest, FailedLoudnessAnalysisSurvivesTagEdits) {

  QTemporaryDir dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(dir.isValid());
  ASSERT_NO_FATAL_FAILURE(WriteWavFile(dir.filePath(u"track.wav"_s), 1, 5));
  backend_->AddDirectory(dir.path());
  ScanDirectoryToCollection(dir.path());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.size());
  const Song original = songs.first();
  ASSERT_TRUE(original.needs_ebur128_analysis());
  ASSERT_EQ(1, backend_->SongsWithMissingLoudnessCharacteristics(1).size());

  // A tag may already supply the integrated loudness even if decoding fails.
  Song analyzed = original;
  analyzed.set_ebur128_integrated_loudness_lufs(-14.0);
  analyzed.set_ebur128_analysis_failed(true);
  backend_->AddOrUpdateSongs({analyzed});
  Song edited = original;
  edited.set_title(u"Updated title"_s);
  backend_->UpdateEditedSongs({edited}, {original});
  const Song saved = backend_->GetSongById(original.id());
  EXPECT_EQ(edited.title(), saved.title());
  EXPECT_TRUE(saved.ebur128_analysis_failed());
  EXPECT_FALSE(saved.needs_ebur128_analysis());
  EXPECT_FALSE(saved.ebur128_loudness_range_lu().has_value());
  EXPECT_EQ(analyzed.ebur128_integrated_loudness_lufs(), saved.ebur128_integrated_loudness_lufs());
  EXPECT_TRUE(backend_->SongsWithMissingLoudnessCharacteristics(1).isEmpty());

}

#ifdef HAVE_EBUR128
// Tags can be read from a file whose audio can't be decoded. Retry when the file changes.
TEST_F(CollectionWatcherTest, FailedLoudnessAnalysisIsNotRepeated) {

  QTemporaryDir dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(dir.isValid());
  const QString filename = dir.filePath(u"track.wav"_s);
  ASSERT_NO_FATAL_FAILURE(WriteWavFile(filename, 1, 5));
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QByteArray valid_data = file.readAll();
  file.close();
  QByteArray invalid_data = valid_data;
  invalid_data[20] = '\x34';
  invalid_data[21] = '\x12';
  ASSERT_NO_FATAL_FAILURE(WriteFile(filename, invalid_data));
  ASSERT_NO_FATAL_FAILURE(SetModificationTime(filename, QDateTime::currentDateTime().addSecs(-60)));

  // Analysis runs off the main thread. A file-backed database shares the collection across threads.
  QTemporaryDir database_dir(QDir::current().filePath(u"collectionwatcher_db-XXXXXX"_s));
  ASSERT_TRUE(database_dir.isValid());
  database_ = make_shared<Database>(nullptr, nullptr, database_dir.filePath(u"collection.db"_s));
  backend_ = make_shared<CollectionBackend>();
  backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  const auto close_database = qScopeGuard([this]() { backend_->Close(); });
  const ScopedCollectionSetting loudness_analysis(CollectionSettings::kSongENUR128LoudnessAnalysis, true);
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  backend_->AddDirectory(dir.path());
  const auto scan = [this, &dir]() {
    ScanResult result;
    const std::unique_ptr<QThread> thread(QThread::create([this, &dir, &result]() {
      result = ScanDirectoryToCollection(dir.path());
      backend_->Close();
    }));
    thread->start();
    thread->wait();
    QCoreApplication::processEvents();  // Deliver the queued backend updates.
    return result;
  };

  scan();
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.size());
  EXPECT_TRUE(songs.first().ebur128_analysis_failed());
  EXPECT_FALSE(songs.first().ebur128_integrated_loudness_lufs().has_value());
  EXPECT_FALSE(songs.first().ebur128_loudness_range_lu().has_value());
  EXPECT_TRUE(backend_->SongsWithMissingLoudnessCharacteristics(1).isEmpty());

  const ScanResult unchanged = scan();
  EXPECT_EQ(0, unchanged.new_or_updated);
  EXPECT_EQ(0, unchanged.touched);

  ASSERT_NO_FATAL_FAILURE(WriteFile(filename, valid_data));
  scan();
  const SongList changed = backend_->GetAllSongs();
  ASSERT_EQ(1, changed.size());
  EXPECT_EQ(songs.first().id(), changed.first().id());
  EXPECT_FALSE(changed.first().ebur128_analysis_failed());
  EXPECT_TRUE(changed.first().ebur128_integrated_loudness_lufs().has_value());
  EXPECT_TRUE(changed.first().ebur128_loudness_range_lu().has_value());
  EXPECT_TRUE(backend_->SongsWithMissingLoudnessCharacteristics(1).isEmpty());

}
#endif  // HAVE_EBUR128

// A media file moved to another directory in the collection is found by fingerprint, and keeps its song, also when the old directory is scanned in the same transaction.
TEST_F(CollectionWatcherTest, MediaFileMovedToAnotherDirectoryIsFoundByFingerprint) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  // One media file is moved to a directory scanned after the old directory, and one to a directory scanned before the old directory.
  for (const QStringList &directory_names : QList<QStringList>{{u"A"_s, u"B"_s}, {u"D"_s, u"C"_s}}) {
    const QString old_directory = temp_dir.filePath(directory_names.at(0));
    const QString new_directory = temp_dir.filePath(directory_names.at(1));
    ASSERT_TRUE(QDir().mkpath(old_directory));
    ASSERT_TRUE(QDir().mkpath(new_directory));
  }
  const QString old_filename = temp_dir.filePath(u"A/track.wav"_s);
  const QString old_filename2 = temp_dir.filePath(u"D/track2.wav"_s);
  WriteWavFile(old_filename, 1);
  if (HasFatalFailure()) return;
  WriteWavFile(old_filename2, 2);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path(), true);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    if (song.fingerprint().isEmpty() || song.fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";
  }
  // The song ID of each media file, so each moved media file is checked against its own song.
  QHash<QString, int> song_ids;
  for (const Song &song : songs) song_ids.insert(song.url().toLocalFile(), song.id());
  ASSERT_TRUE(song_ids.contains(old_filename));
  ASSERT_TRUE(song_ids.contains(old_filename2));

  // Move the media files, from A to B, which is scanned after A, and from D to C, which is scanned before D.
  // The directories are scanned in this order in one transaction, the order of the directories found when scanning the whole directory isn't defined.
  const QString new_filename = temp_dir.filePath(u"B/track.wav"_s);
  const QString new_filename2 = temp_dir.filePath(u"C/track2.wav"_s);
  ASSERT_TRUE(QFile::rename(old_filename, new_filename));
  ASSERT_TRUE(QFile::rename(old_filename2, new_filename2));
  const QStringList subdirectories = QStringList() << temp_dir.filePath(u"A"_s) << temp_dir.filePath(u"B"_s) << temp_dir.filePath(u"C"_s) << temp_dir.filePath(u"D"_s);
  const ScanResult scan = ScanDirectoryToCollection(temp_dir.path(), true, subdirectories);
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  QHash<QString, int> moved_song_ids;
  const SongList moved_songs = backend_->GetAllSongs();
  ASSERT_EQ(2, moved_songs.count());
  for (const Song &song : moved_songs) {
    EXPECT_FALSE(song.unavailable()) << song.url().toLocalFile().toStdString();
    moved_song_ids.insert(song.url().toLocalFile(), song.id());
  }
  ASSERT_TRUE(moved_song_ids.contains(new_filename));
  ASSERT_TRUE(moved_song_ids.contains(new_filename2));
  EXPECT_EQ(song_ids.value(old_filename), moved_song_ids.value(new_filename));
  EXPECT_EQ(song_ids.value(old_filename2), moved_song_ids.value(new_filename2));

}

// Identical media files moved together, by renaming their directory, all keep their own song.
TEST_F(CollectionWatcherTest, IdenticalMediaFilesMovedTogetherKeepTheirSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"A"_s)));
  const QStringList names = QStringList() << u"four.wav"_s << u"one.wav"_s << u"three.wav"_s << u"two.wav"_s;
  for (const QString &name : names) {
    WriteWavFile(temp_dir.filePath(u"A/"_s + name), 1);
    if (HasFatalFailure()) return;
  }
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path(), true);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(names.count(), songs.count());
  QHash<QString, int> song_ids;
  for (const Song &song : songs) {
    if (song.fingerprint().isEmpty() || song.fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";
    song_ids.insert(song.url().fileName(), song.id());
  }

  ASSERT_TRUE(QDir().rename(temp_dir.filePath(u"A"_s), temp_dir.filePath(u"B"_s)));
  const ScanResult scan = ScanDirectoryToCollection(temp_dir.path(), true, QStringList() << temp_dir.filePath(u"A"_s) << temp_dir.filePath(u"B"_s));
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  const SongList moved_songs = backend_->GetAllSongs();
  ASSERT_EQ(names.count(), moved_songs.count());
  QHash<QString, int> moved_song_ids;
  for (const Song &song : moved_songs) {
    EXPECT_FALSE(song.unavailable()) << song.url().toLocalFile().toStdString();
    EXPECT_EQ(temp_dir.filePath(u"B/"_s + song.url().fileName()), song.url().toLocalFile());
    moved_song_ids.insert(song.url().fileName(), song.id());
  }
  EXPECT_EQ(song_ids, moved_song_ids);

}

// A copy found before the moved file must not take the song and its statistics.
TEST_F(CollectionWatcherTest, MediaFileMovedAndCopiedAddsBoth) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"A"_s)));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"B"_s)));
  const QString old_filename = temp_dir.filePath(u"A/one.wav"_s);
  WriteWavFile(old_filename, 1);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path(), true);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  if (songs.first().fingerprint().isEmpty() || songs.first().fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";

  // The root is always scanned before its subdirectories.
  ASSERT_TRUE(QFile::copy(old_filename, temp_dir.filePath(u"copy.wav"_s)));
  ASSERT_TRUE(QFile::rename(old_filename, temp_dir.filePath(u"B/one.wav"_s)));
  const ScanResult scan = ScanDirectoryToCollection(temp_dir.path(), true, {temp_dir.filePath(u"A"_s), temp_dir.filePath(u"B"_s)});
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  const SongList songs_after_scan = backend_->GetAllSongs();
  ASSERT_EQ(2, songs_after_scan.count());
  QStringList filenames;
  for (const Song &song : songs_after_scan) {
    EXPECT_FALSE(song.unavailable()) << song.url().toLocalFile().toStdString();
    filenames << song.url().fileName();
    EXPECT_EQ(song.url().fileName() == u"one.wav"_s, song.id() == songs.first().id());
  }
  filenames.sort();
  EXPECT_EQ(QStringList() << u"copy.wav"_s << u"one.wav"_s, filenames);

}

// Identical media files with their own CUE sheets moved together keep the CUE songs of their own CUE sheet.
TEST_F(CollectionWatcherTest, IdenticalMediaFilesWithCueSheetsMovedTogetherKeepTheirSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"A"_s)));
  const QStringList names = QStringList() << u"one"_s << u"two"_s;
  for (const QString &name : names) {
    WriteWavFile(temp_dir.filePath(u"A/"_s + name + u".wav"_s), 1);
    if (HasFatalFailure()) return;
    QByteArray cue;
    cue += "PERFORMER \"Artist\"\n";
    cue += "TITLE \"Album\"\n";
    cue += "FILE \"" + name.toUtf8() + ".wav\" WAVE\n";
    cue += "  TRACK 01 AUDIO\n";
    cue += "    TITLE \"" + name.toUtf8() + " first\"\n";
    cue += "    INDEX 01 00:00:00\n";
    cue += "  TRACK 02 AUDIO\n";
    cue += "    TITLE \"" + name.toUtf8() + " second\"\n";
    cue += "    INDEX 01 00:05:00\n";
    WriteFile(temp_dir.filePath(u"A/"_s + name + u".cue"_s), cue);
    if (HasFatalFailure()) return;
  }
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path(), true);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(4, songs.count());
  QHash<QString, int> song_ids;
  for (const Song &song : songs) {
    if (song.fingerprint().isEmpty() || song.fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";
    song_ids.insert(song.title(), song.id());
  }
  ASSERT_EQ(4, song_ids.count());

  ASSERT_TRUE(QDir().rename(temp_dir.filePath(u"A"_s), temp_dir.filePath(u"B"_s)));
  const ScanResult scan = ScanDirectoryToCollection(temp_dir.path(), true, QStringList() << temp_dir.filePath(u"A"_s) << temp_dir.filePath(u"B"_s));
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  const SongList moved_songs = backend_->GetAllSongs();
  ASSERT_EQ(4, moved_songs.count());
  QHash<QString, int> moved_song_ids;
  for (const Song &song : moved_songs) {
    EXPECT_FALSE(song.unavailable()) << song.title().toStdString();
    EXPECT_EQ(temp_dir.filePath(u"B"_s), song.url().toLocalFile().section(u'/', 0, -2));
    moved_song_ids.insert(song.title(), song.id());
  }
  EXPECT_EQ(song_ids, moved_song_ids);

}

// The renamed file is scanned first. Its new section starts at the same
// offset as a section of the other release and must not take that song's ID.
TEST_F(CollectionWatcherTest, IdenticalMediaFilesWithRenamedCueKeepSectionsTogether) {

  QTemporaryDir dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(dir.isValid());
  const QString a = dir.filePath(u"A"_s);
  const QString b = dir.filePath(u"B"_s);
  ASSERT_TRUE(QDir().mkpath(a));
  ASSERT_TRUE(QDir().mkpath(b));
  const auto write_cue = [](const QString &path, const QByteArray &filename, const QByteArray &second, const bool third = false) {
    QByteArray cue = "PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"" + filename +
                     "\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
                     "  TRACK 02 AUDIO\n    INDEX 01 00:" + second + ":00\n";
    if (third) cue += "  TRACK 03 AUDIO\n    INDEX 01 00:07:00\n";
    WriteFile(path, cue);
  };
  ASSERT_NO_FATAL_FAILURE(WriteWavFile(a + u"/one.wav"_s, 1));
  ASSERT_NO_FATAL_FAILURE(write_cue(a + u"/one.cue"_s, "one.wav", "05"));
  ASSERT_TRUE(QFile::copy(a + u"/one.wav"_s, a + u"/two.wav"_s));
  ASSERT_NO_FATAL_FAILURE(write_cue(a + u"/two.cue"_s, "two.wav", "07"));
  backend_->AddDirectory(dir.path());
  ScanDirectoryToCollection(dir.path(), true);
  const SongList original = backend_->GetAllSongs();
  ASSERT_EQ(4, original.size());
  QHash<int, QString> new_names;
  for (const Song &song : original) {
    if (song.fingerprint().isEmpty() || song.fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";
    new_names.insert(song.id(), song.url().fileName() == u"one.wav"_s ? u"renamed.wav"_s : u"two.wav"_s);
  }

  ASSERT_TRUE(QFile::rename(a + u"/one.wav"_s, dir.filePath(u"renamed.wav"_s)));
  ASSERT_TRUE(QFile::remove(a + u"/one.cue"_s));
  ASSERT_NO_FATAL_FAILURE(write_cue(dir.filePath(u"renamed.cue"_s), "renamed.wav", "05", true));
  ASSERT_TRUE(QFile::rename(a + u"/two.wav"_s, b + u"/two.wav"_s));
  ASSERT_TRUE(QFile::rename(a + u"/two.cue"_s, b + u"/two.cue"_s));
  const ScanResult scan = ScanDirectoryToCollection(dir.path(), true, {a, b});
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);
  const SongList moved = backend_->GetAllSongs();
  ASSERT_EQ(5, moved.size());
  for (const Song &song : moved) {
    EXPECT_FALSE(song.unavailable());
    if (song.track() == 3) {
      EXPECT_EQ(u"renamed.wav"_s, song.url().fileName());
      EXPECT_FALSE(new_names.contains(song.id()));
    }
    else {
      EXPECT_EQ(new_names.take(song.id()), song.url().fileName());
    }
  }
  EXPECT_TRUE(new_names.isEmpty());

}

// When the file system watcher lost changes, the collection is scanned, so a new directory is found before the next full scan.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowFindsNewDirectory) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(u"01.mp3"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  // Without monitoring, the new directory is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // The modification times are in seconds, the collection directory needs a new one to be scanned again.
  QThread::sleep(1);
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"New album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"New album/01.mp3"_s)));

  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  ASSERT_TRUE(spy_new_or_updated.wait(10000));

  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  filenames.sort();
  EXPECT_EQ(QStringList() << temp_dir.filePath(u"01.mp3"_s) << temp_dir.filePath(u"New album/01.mp3"_s), filenames);

}

#ifdef Q_OS_UNIX
// Regression test: a link to a directory above it was scanned again and again through the link, up to the limit of links in a path, which added the songs many times.
TEST_F(CollectionWatcherTest, LinkToParentDirectoryIsNotScanned) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path + u"/Album"_s));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Other/A"_s)));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Other/B"_s)));
  for (const QString &filename : QStringList{collection_path + u"/Album/01.mp3"_s, temp_dir.filePath(u"Other/A/02.mp3"_s), temp_dir.filePath(u"Other/B/03.mp3"_s)}) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    MakeReadable(filename);
  }
  // Links to the directories above the songs.
  ASSERT_TRUE(QFile::link(temp_dir.path(), collection_path + u"/Album/Up"_s));
  ASSERT_TRUE(QFile::link(collection_path + u"/Album"_s, collection_path + u"/Album/Self"_s));
  // Links to directories outside the collection, which are scanned, A and B link to each other.
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Other/A"_s), collection_path + u"/A"_s));
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Other/B"_s), temp_dir.filePath(u"Other/A/B"_s)));
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Other/A"_s), temp_dir.filePath(u"Other/B/A"_s)));

  backend_->AddDirectory(collection_path);
  const ScanResult result = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(3, result.new_or_updated);

  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  filenames.sort();
  EXPECT_EQ(QStringList() << collection_path + u"/A/02.mp3"_s << collection_path + u"/A/B/03.mp3"_s << collection_path + u"/Album/01.mp3"_s, filenames);

}

// The collection directory is a link, so the directory the link in it points to is only above the collection directory with the links resolved.
TEST_F(CollectionWatcherTest, LinkToParentDirectoryOfLinkedCollectionIsNotScanned) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Data/Music/Album"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Data/Music/Album/01.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"Data/Music/Album/01.mp3"_s));
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Data/Music"_s), collection_path));
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Data"_s), temp_dir.filePath(u"Data/Music/Album/Up"_s)));

  backend_->AddDirectory(collection_path);
  const ScanResult result = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(1, result.new_or_updated);
  EXPECT_EQ(1, backend_->GetAllSongs().count());

}

// Regression test: the collection directory is a link to the directory it's in, it was not scanned, since it's a link to a directory above it.
TEST_F(CollectionWatcherTest, CollectionDirectoryLinkToParentDirectoryIsScanned) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Album"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/01.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"Album/01.mp3"_s));
  const QString collection_path = temp_dir.filePath(u"Library"_s);
  ASSERT_TRUE(QFile::link(temp_dir.path(), collection_path));

  backend_->AddDirectory(collection_path);
  const ScanResult result = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(1, result.new_or_updated);

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(collection_path + u"/Album/01.mp3"_s, songs.first().url().toLocalFile());

}

// Regression test: a subdirectory in a link to a directory above it, which was saved before, is not a link itself, so it was scanned again, its songs are removed instead.
TEST_F(CollectionWatcherTest, SavedSubdirectoryInLinkToParentDirectoryIsRemoved) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, collection_path + u"/Album/01.mp3"_s));
  MakeReadable(collection_path + u"/Album/01.mp3"_s);
  ASSERT_TRUE(QFile::link(temp_dir.path(), collection_path + u"/Album/Up"_s));
  const QString linked_album_path = collection_path + u"/Album/Up/Music/Album"_s;

  backend_->AddDirectory(collection_path);
  ASSERT_NO_FATAL_FAILURE(SeedLegacyLinkedDirectory(linked_album_path));
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  const ScanResult result = ScanDirectoryToCollection(collection_path, false, QStringList() << collection_path << linked_album_path);
  EXPECT_EQ(1, result.new_or_updated);
  // Like a deleted file, the song is deleted or marked unavailable, depending on the settings.
  EXPECT_EQ(1, result.deleted + result.unavailable);

  QStringList available_filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (!song.unavailable()) available_filenames << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << collection_path + u"/Album/01.mp3"_s, available_filenames);

  // The subdirectory is removed, so it's not watched anymore.
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  for (const CollectionSubdirectory &subdir : subdirs) {
    EXPECT_FALSE(subdir.path.startsWith(collection_path + u"/Album/Up"_s)) << subdir.path.toStdString();
  }

}

// Regression test: when a link to a directory outside the collection was replaced by a link to a directory above it, only the directory with the link was changed, and the known subdirectory in it was not scanned, so its songs and subdirectories were kept.
TEST_F(CollectionWatcherTest, LinkReplacedByLinkToParentDirectoryRemovesSavedSubdirectories) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Other/Album"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Other/Album/01.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"Other/Album/01.mp3"_s));
  const QString link_path = collection_path + u"/External"_s;
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Other"_s), link_path));

  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(collection_path);
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  ASSERT_EQ(3, backend_->SubdirsInDirectory(1).count());

  ASSERT_TRUE(QFile::remove(link_path));
  ASSERT_TRUE(QFile::link(temp_dir.path(), link_path));

  // Only the changed directory is scanned, not the saved subdirectories.
  const ScopedCollectionSetting startup_scan_disabled(CollectionSettings::kStartupScan, false);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, backend_->SubdirsInDirectory(1));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "DirectoryChanged", Q_ARG(QString, collection_path)));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RescanPathsNow"));

  int unavailable = 0;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.unavailable()) ++unavailable;
  }
  // Like a deleted file, the song is deleted or marked unavailable, depending on the settings.
  EXPECT_EQ(songs.count(), unavailable);
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  ASSERT_EQ(1, subdirs.count());
  EXPECT_EQ(collection_path, subdirs.first().path);

}

// Regression test: a saved subdirectory in a link to a directory above it got the same watch as the directory it is, so removing it also removed the watch of that directory, and changes to it were not found anymore.
TEST_F(CollectionWatcherTest, RemovedSubdirectoryInLinkToParentDirectoryKeepsWatch) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString album_path = collection_path + u"/Album"_s;
  ASSERT_TRUE(QDir().mkpath(album_path));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/01.mp3"_s));
  MakeReadable(album_path + u"/01.mp3"_s);
  ASSERT_TRUE(QFile::link(temp_dir.path(), album_path + u"/Up"_s));

  // The subdirectory in the link was saved by a version which scanned it, it's watched after the album directory, which it is.
  // The directories are saved with their modification times, so only the subdirectory in the link is scanned, like at startup.
  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(collection_path);
  const QStringList subdir_paths = QStringList() << collection_path << album_path << album_path + u"/Up/Music/Album"_s;
  CollectionSubdirectoryList subdirs;
  for (const QString &path : subdir_paths) {
    CollectionSubdirectory subdir;
    subdir.directory_id = 1;
    subdir.path = path;
    subdir.mtime = QFileInfo(path).lastModified().toSecsSinceEpoch();
    subdirs << subdir;
  }
  backend_->AddOrUpdateSubdirs(subdirs);

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, subdirs);
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // A file added to the album directory is found by watching it.
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/02.mp3"_s));
  MakeReadable(album_path + u"/02.mp3"_s);
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  EXPECT_TRUE(filenames.contains(album_path + u"/02.mp3"_s));

}

// Regression test: after the file system watcher overflowed, a saved subdirectory in a link to a directory above it was watched again, so removing it also removed the watch of the directory it is.
TEST_F(CollectionWatcherTest, OverflowWithSubdirectoryInLinkToParentDirectoryKeepsWatch) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString album_path = collection_path + u"/Album"_s;
  ASSERT_TRUE(QDir().mkpath(album_path));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/01.mp3"_s));
  MakeReadable(album_path + u"/01.mp3"_s);
  ASSERT_TRUE(QFile::link(temp_dir.path(), album_path + u"/Up"_s));

  // The subdirectory in the link was saved by a version which scanned it.
  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(collection_path);
  const QStringList subdir_paths = QStringList() << collection_path << album_path << album_path + u"/Up/Music/Album"_s;
  CollectionSubdirectoryList subdirs;
  for (const QString &path : subdir_paths) {
    CollectionSubdirectory subdir;
    subdir.directory_id = 1;
    subdir.path = path;
    subdir.mtime = QFileInfo(path).lastModified().toSecsSinceEpoch();
    subdirs << subdir;
  }
  backend_->AddOrUpdateSubdirs(subdirs);
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // Without the scan at startup, the subdirectory in the link is still there when the watches are added again after the overflow, and it's removed by the scan for the overflow.
  const ScopedCollectionSetting startup_scan_disabled(CollectionSettings::kStartupScan, false);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, subdirs);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RescanPathsNow"));
  QCoreApplication::processEvents();
  ASSERT_EQ(2, backend_->SubdirsInDirectory(1).count());

  // A file added to the album directory is found by watching it.
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/02.mp3"_s));
  MakeReadable(album_path + u"/02.mp3"_s);
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  EXPECT_TRUE(filenames.contains(album_path + u"/02.mp3"_s));

}

// Regression test: with the collection in the root directory, the directories above the path were checked up to the root directory, which is its own parent, so it never stopped.
TEST_F(CollectionWatcherTest, LinkCheckStopsAtRootDirectoryCollection) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Album"_s)));
  ASSERT_TRUE(QFile::link(temp_dir.path(), temp_dir.filePath(u"Album/Up"_s)));
  const QString root_path = QDir::rootPath();

  // Checked in another thread, so the test fails instead of hanging when it doesn't stop, the thread is left running then.
  const auto check = [root_path](const QString &path) {
    auto result = std::make_shared<std::promise<bool>>();
    std::future<bool> future = result->get_future();
    std::thread([result, root_path, path]() { result->set_value(CollectionWatcher::IsInsideLinkToParentDirectory(root_path, path)); }).detach();
    return future;
  };

  std::future<bool> album = check(temp_dir.filePath(u"Album"_s));
  ASSERT_EQ(std::future_status::ready, album.wait_for(std::chrono::seconds(10)));
  EXPECT_FALSE(album.get());

  std::future<bool> linked_album = check(temp_dir.filePath(u"Album/Up/Album"_s));
  ASSERT_EQ(std::future_status::ready, linked_album.wait_for(std::chrono::seconds(10)));
  EXPECT_TRUE(linked_album.get());

  // The collection directory itself is not checked.
  std::future<bool> root = check(root_path);
  ASSERT_EQ(std::future_status::ready, root.wait_for(std::chrono::seconds(10)));
  EXPECT_FALSE(root.get());

}

// When a link to a directory above it changes, the subdirectories in it which were saved before are not changed themselves, they're also removed.
TEST_F(CollectionWatcherTest, ChangedLinkToParentDirectoryRemovesSavedSubdirectories) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, collection_path + u"/Album/01.mp3"_s));
  MakeReadable(collection_path + u"/Album/01.mp3"_s);
  const QString link_path = collection_path + u"/Up"_s;
  ASSERT_TRUE(QFile::link(temp_dir.path(), link_path));

  backend_->AddDirectory(collection_path);
  ASSERT_NO_FATAL_FAILURE(SeedLegacyLinkedDirectory(link_path + u"/Music"_s));
  CollectionSubdirectory link_subdir;
  link_subdir.directory_id = 1;
  link_subdir.path = link_path;
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << link_subdir);
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // Only the changed directory is scanned, not the saved subdirectories.
  const ScopedCollectionSetting startup_scan_disabled(CollectionSettings::kStartupScan, false);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, backend_->SubdirsInDirectory(1));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "DirectoryChanged", Q_ARG(QString, link_path)));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RescanPathsNow"));

  int unavailable = 0;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.unavailable()) ++unavailable;
  }
  // Like a deleted file, the song is deleted or marked unavailable, depending on the settings.
  EXPECT_EQ(songs.count(), unavailable);
  EXPECT_TRUE(backend_->SubdirsInDirectory(1).isEmpty());

}
#endif

// When the file system watcher lost changes, a changed file in a directory which wasn't changed itself is also found.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowFindsChangedFile) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"01.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  // Without monitoring, the changed file is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  const QDateTime directory_mtime = QFileInfo(temp_dir.path()).lastModified();

  // Changing a file in place doesn't change the modification time of the directory.
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadWrite));
  const QDateTime file_mtime = QDateTime::currentDateTime().addSecs(10);
  ASSERT_TRUE(file.setFileTime(file_mtime, QFileDevice::FileModificationTime));
  file.close();
  ASSERT_EQ(directory_mtime, QFileInfo(temp_dir.path()).lastModified());

  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  QSignalSpy spy_touched(&watcher, &CollectionWatcher::SongsMTimeUpdated);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  EXPECT_GT(spy_new_or_updated.count() + spy_touched.count(), 0);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(file_mtime.toSecsSinceEpoch(), songs.first().mtime());

}

// When the scan for the overflow is stopped, it's done again when the rescan is resumed.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanStoppedIsDoneAgain) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(u"01.mp3"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  // Without monitoring, the new directory is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // The modification times are in seconds, the collection directory needs a new one to be scanned again.
  QThread::sleep(1);
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"New album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"New album/01.mp3"_s)));

  // Stop the scan for the overflow when it starts, like the user stopping the scan, there are no changed paths, so it's the only scan.
  QMetaObject::Connection stop_connection = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, &CollectionWatcher::Stop, Qt::DirectConnection);
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }
  QObject::disconnect(stop_connection);
  ASSERT_EQ(1, spy_scan_started.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

  // Resuming the rescan does the scan for the overflow again.
  watcher.SetRescanPaused(false);
  EXPECT_EQ(2, backend_->GetAllSongs().count());

}

// When a watched directory is deleted and created again while the file system watcher overflows, the removal of its watch is lost too, it's watched again after the overflow.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowWatchesRecreatedDirectory) {

  QFile max_queued_events_file(u"/proc/sys/fs/inotify/max_queued_events"_s);
  const int max_queued_events = max_queued_events_file.open(QIODevice::ReadOnly) ? max_queued_events_file.readAll().trimmed().toInt() : -1;
  if (max_queued_events <= 0 || max_queued_events > 100000) {
    GTEST_SKIP() << "Can't overflow the inotify event queue, max_queued_events is" << max_queued_events;
  }

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkdir(u"Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/01.mp3"_s)));

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // Fill the event queue before the events are read, so the events for deleting the directory and creating it again are lost.
  // The changes alternate between two files, the kernel only merges an event with the same event before it.
  const QStringList filenames_to_change = QStringList() << temp_dir.filePath(u"a.jpg"_s) << temp_dir.filePath(u"b.jpg"_s);
  for (const QString &filename : filenames_to_change) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }
  for (int i = 0; i < max_queued_events; ++i) {
    const QFileDevice::Permissions permissions = (i / 2) % 2 == 0 ? (QFile::ReadOwner | QFile::WriteOwner) : (QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup);
    ASSERT_TRUE(QFile::setPermissions(filenames_to_change.value(i % 2), permissions));
  }
  ASSERT_TRUE(QDir(temp_dir.filePath(u"Album"_s)).removeRecursively());
  ASSERT_TRUE(root.mkdir(u"Album"_s));

  // The rescan of the changed paths and the scan for the overflow.
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  // A file added to the directory created again is found by watching it.
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/02.mp3"_s)));
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  EXPECT_TRUE(filenames.contains(temp_dir.filePath(u"Album/02.mp3"_s)));

}

// Adding the watches again after the file system watcher overflowed doesn't overflow it again, even with more watched directories than events fit in the event queue.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowWithManyDirectoriesDoesNotOverflowAgain) {

  QFile max_queued_events_file(u"/proc/sys/fs/inotify/max_queued_events"_s);
  const int max_queued_events = max_queued_events_file.open(QIODevice::ReadOnly) ? max_queued_events_file.readAll().trimmed().toInt() : -1;
  if (max_queued_events <= 0 || max_queued_events > 100000) {
    GTEST_SKIP() << "Can't overflow the inotify event queue, max_queued_events is" << max_queued_events;
  }

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  for (int i = 0; i <= max_queued_events; ++i) {
    ASSERT_TRUE(root.mkdir(QString::number(i)));
  }

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());

  FileSystemWatcherInterface *fs_watcher = watcher.findChild<FileSystemWatcherInterface*>();
  ASSERT_TRUE(fs_watcher);
  QSignalSpy spy_overflow(fs_watcher, &FileSystemWatcherInterface::Overflow);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));

  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(30000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(30000));
  }
  QCoreApplication::processEvents();
  EXPECT_EQ(0, spy_overflow.count());

}

// When the rescan is paused after the overflow, the scan for it is done when the rescan is resumed.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanWaitsForPausedRescan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(u"01.mp3"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  // Without monitoring, the new directory is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // The modification times are in seconds, the collection directory needs a new one to be scanned again.
  QThread::sleep(1);
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"New album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"New album/01.mp3"_s)));

  // The rescan timer is started before the rescan is paused.
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  watcher.SetRescanPaused(true);
  // Nothing is scanned while the rescan is paused, the rescan timer takes 2 seconds.
  EXPECT_FALSE(spy_compilations.wait(3000));
  EXPECT_EQ(0, spy_scan_started.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

  watcher.SetRescanPaused(false);
  EXPECT_EQ(2, backend_->GetAllSongs().count());

}

// Regression test: the changed paths were scanned while the rescan was paused, like while files are organized, when the rescan timer was started before it was paused.
TEST_F(CollectionWatcherTest, ChangedPathsWaitForPausedRescan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"01.mp3"_s));

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"02.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"02.mp3"_s));

  // The rescan timer is started before the rescan is paused, the change from the file system watcher only queues the path while it's paused.
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "DirectoryChanged", Q_ARG(QString, temp_dir.path())));
  watcher.SetRescanPaused(true);
  // Nothing is scanned while the rescan is paused, the rescan timer takes 2 seconds, also not when it's rescanned now.
  EXPECT_FALSE(spy_compilations.wait(3000));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RescanPathsNow"));
  EXPECT_EQ(0, spy_compilations.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

  // The changed path is scanned when the rescan is resumed.
  watcher.SetRescanPaused(false);
  EXPECT_EQ(2, backend_->GetAllSongs().count());

}

// Regression test: only the changed paths waited while the rescan was paused, like while files are organized, the other scans deleted the song of a file which was moved, before the collection had its new path, and its play count was lost.
TEST_F(CollectionWatcherTest, ScansWaitForPausedRescan) {

  enum class Scan { Incremental, Periodic, Full, RescanSongs };

  // Unavailable songs are deleted.
  const ScopedCollectionSetting mark_songs_unavailable(CollectionSettings::kMarkSongsUnavailable, false);
  // Only the requested scans find the moved file, not the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  for (const Scan scan : {Scan::Incremental, Scan::Periodic, Scan::Full, Scan::RescanSongs}) {

    SCOPED_TRACE(static_cast<int>(scan));

    // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
    QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
    ASSERT_TRUE(temp_dir.isValid());
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
    MakeReadable(temp_dir.filePath(u"01.mp3"_s));

    backend_->AddDirectory(temp_dir.path());
    const CollectionDirectory dir = backend_->GetAllDirectories().constLast();
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    ConnectWatcherToBackend(&watcher);
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
    ASSERT_EQ(1, backend_->FindSongsInDirectory(dir.id).count());
    const Song song = backend_->FindSongsInDirectory(dir.id).constFirst();
    backend_->IncrementPlayCount(song.id());

    // The modification times are in seconds, the collection directory needs a new one to be scanned again.
    QThread::sleep(1);
    watcher.SetRescanPaused(true);
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"New"_s));
    ASSERT_TRUE(QFile::rename(temp_dir.filePath(u"01.mp3"_s), temp_dir.filePath(u"New/01.mp3"_s)));

    QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
    switch (scan) {
      case Scan::Incremental:
        watcher.IncrementalScanAsync();
        break;
      case Scan::Periodic:
        CollectionWatcherTestAccess::SetLastScanTime(watcher, 0, dir.id);
        CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
        break;
      case Scan::Full:
        watcher.FullScanAsync();
        break;
      case Scan::RescanSongs:
        watcher.RescanSongsAsync(SongList() << song);
        break;
    }
    QCoreApplication::processEvents();
    EXPECT_EQ(0, spy_scan_started.count());

    // The collection gets the new path after the scan was requested.
    backend_->SongPathChanged(song, QFileInfo(temp_dir.filePath(u"New/01.mp3"_s)), dir.id);

    // The scan is done once when the rescan is resumed.
    watcher.SetRescanPaused(false);
    EXPECT_EQ(1, spy_scan_started.count());
    watcher.SetRescanPaused(false);
    EXPECT_EQ(1, spy_scan_started.count());

    const SongList songs = backend_->FindSongsInDirectory(dir.id);
    ASSERT_EQ(1, songs.count());
    EXPECT_EQ(song.id(), songs.constFirst().id());
    EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"New/01.mp3"_s)), songs.constFirst().url());
    EXPECT_EQ(1, songs.constFirst().playcount());

  }

}

// Regression test: a directory added while the rescan was paused, like while files are organized, was scanned right away.
TEST_F(CollectionWatcherTest, AddedDirectoriesWaitForPausedRescan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList names = QStringList() << u"First"_s << u"Removed"_s;
  for (const QString &name : names) {
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(name));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(name + u"/01.mp3"_s)));
    MakeReadable(temp_dir.filePath(name + u"/01.mp3"_s));
    backend_->AddDirectory(temp_dir.filePath(name));
  }
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(2, dirs.count());

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);

  watcher.SetRescanPaused(true);
  for (const CollectionDirectory &dir : dirs) {
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
  }
  EXPECT_EQ(0, spy_scan_started.count());
  EXPECT_EQ(0, backend_->GetAllSongs().count());

  // A directory which is removed again before the rescan is resumed is not scanned.
  watcher.RemoveDirectory(dirs.at(1));

  watcher.SetRescanPaused(false);
  EXPECT_EQ(1, spy_scan_started.count());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(dirs.at(0).id, songs.constFirst().directory_id());

}

// The periodic scan runs less than an hour after a day has passed since the last scan, not only at the next check a day later.
TEST_F(CollectionWatcherTest, PeriodicScanRunsADayAfterTheLastScan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);

  // The last scan finished a minute after a check of the timer, the checks after it are simulated by moving the time of the last scan back.
  const qint64 interval_secs = CollectionWatcherTestAccess::PeriodicScanInterval(watcher) / kMsecPerSec;
  ASSERT_GT(interval_secs, 60);
  qint64 secs_since_last_scan = 0;
  for (qint64 check = 1; check <= 2 * kSecsPerDay / interval_secs && spy_scan_started.isEmpty(); ++check) {
    secs_since_last_scan = (check * interval_secs) - 60;
    CollectionWatcherTestAccess::SetLastScanTime(watcher, QDateTime::currentSecsSinceEpoch() - secs_since_last_scan);
    CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
  }
  ASSERT_EQ(1, spy_scan_started.count());
  EXPECT_GE(secs_since_last_scan, kSecsPerDay);
  EXPECT_LT(secs_since_last_scan, kSecsPerDay + 3600);

}

// A stopped scan didn't scan all directories, so it doesn't postpone the periodic scan.
TEST_F(CollectionWatcherTest, StoppedScanDoesNotPostponePeriodicScan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());

  const qint64 last_scan_time = QDateTime::currentSecsSinceEpoch() - kSecsPerDay - 60;
  CollectionWatcherTestAccess::SetLastScanTime(watcher, last_scan_time);

  // The scan is stopped when it starts, like with the stop button of the task.
  const QMetaObject::Connection connection = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, [&watcher]() { watcher.Stop(); }, Qt::DirectConnection);
  CollectionWatcherTestAccess::FullScan(watcher);
  QObject::disconnect(connection);
  EXPECT_EQ(last_scan_time, CollectionWatcherTestAccess::LastScanTime(watcher));

  // So the next check of the timer scans.
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
  EXPECT_EQ(1, spy_scan_started.count());
  EXPECT_GE(CollectionWatcherTestAccess::LastScanTime(watcher), scan_time);

}

TEST_F(CollectionWatcherTest, SelectedRescanKeepsSongsWhenNetworkMountBecomesAnEmptyLocalFolder) {

  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const ScopedCollectionSetting delete_removed(CollectionSettings::kMarkSongsUnavailable, false);
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString root = temp_dir.filePath(u"Remote"_s);
  ASSERT_TRUE(QDir().mkdir(root));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, root + u"/01.flac"_s));
  backend_->AddDirectory(root);
  const CollectionDirectory dir = backend_->GetAllDirectories().first();
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  watcher.AddDirectory(dir, {});
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.size());
  CollectionWatcherTestAccess::MarkAsNetworkRoot(watcher, dir);
  ASSERT_TRUE(backend_->NetworkRoots().contains(root));
  ASSERT_TRUE(QDir(temp_dir.path()).rename(u"Remote"_s, u"Disconnected"_s));
  ASSERT_TRUE(QDir().mkdir(root));

  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.RescanSongsAsync(songs, 104);
  ASSERT_TRUE(finished.wait(10000));
  EXPECT_TRUE(finished.first().at(1).toString().contains(u"Cannot read folder"_s));
  ASSERT_EQ(1, AvailableSongs().size());
  EXPECT_EQ(songs.first().id(), backend_->GetAllSongs().first().id());

  // Replaying a deferred startup scan must not promote the empty mount point
  // to a local collection and lose the protection for playlist checks.
  watcher.SetRescanPaused(true);
  watcher.AddDirectory(dir, {});
  watcher.SetRescanPaused(false);
  EXPECT_TRUE(backend_->NetworkRoots().contains(root));
  EXPECT_EQ(1, AvailableSongs().size());
  watcher.RemoveDirectory(dir);
  EXPECT_TRUE(backend_->NetworkRoots().isEmpty());

}

TEST_F(CollectionWatcherTest, FullScanDiscardsRemovalsIfMountIsGoneAtCommit) {

  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const ScopedCollectionSetting delete_removed(CollectionSettings::kMarkSongsUnavailable, false);
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString root = temp_dir.filePath(u"Remote"_s);
  ASSERT_TRUE(QDir().mkdir(root));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, root + u"/01.flac"_s));
  backend_->AddDirectory(root);
  const CollectionDirectory dir = backend_->GetAllDirectories().first();
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  watcher.AddDirectory(dir, {});
  ASSERT_EQ(1, AvailableSongs().size());
  ASSERT_TRUE(QDir(temp_dir.path()).rename(u"Remote"_s, u"Disconnected"_s));
  ASSERT_TRUE(QDir().mkdir(root));

  // Simulate a share that passed the initial mount check before disconnecting.
  bool disconnected = false;
  QObject::connect(&*task_manager_, &TaskManager::TasksChanged, &watcher, [&]() {
    for (const TaskManager::Task &task : task_manager_->GetTasks()) {
      if (!disconnected && task.progress_max > 0 && task.progress == task.progress_max) {
        disconnected = true;
        CollectionWatcherTestAccess::MarkAsNetworkRoot(watcher, dir);
      }
    }
  });
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  watcher.FullScanAsync(106);
  ASSERT_TRUE(finished.wait(10000));
  ASSERT_TRUE(disconnected);
  EXPECT_TRUE(finished.first().at(1).toString().contains(u"Cannot read folder"_s));
  EXPECT_EQ(1, AvailableSongs().size());
  watcher.RemoveDirectory(dir);

}

TEST_F(CollectionWatcherTest, StartupRemembersAnUnmountedShareUntilRemoved) {

  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const ScopedCollectionSetting scan_on_startup(CollectionSettings::kStartupScan, true);
  const ScopedCollectionSetting known_roots(CollectionSettings::kNetworkRoots, QStringList());
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString root = temp_dir.filePath(u"Remote"_s);
  ASSERT_TRUE(QDir().mkdir(root));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, root + u"/01.flac"_s));
  backend_->AddDirectory(root);
  const CollectionDirectory dir = backend_->GetAllDirectories().first();
  {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    ConnectWatcherToBackend(&watcher);
    watcher.AddDirectory(dir, {});
    ASSERT_EQ(1, AvailableSongs().size());
    CollectionWatcherTestAccess::MarkAsNetworkRoot(watcher, dir);
  }
  ASSERT_TRUE(QDir(temp_dir.path()).rename(u"Remote"_s, u"Disconnected"_s));
  ASSERT_TRUE(QDir().mkdir(root));

  const auto restart = [this]() {
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  };
  restart();
  ASSERT_TRUE(backend_->NetworkRoots().contains(root));
  {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    ConnectWatcherToBackend(&watcher);
    QSignalSpy access(&watcher, &CollectionWatcher::ScanAccessChanged);
    watcher.AddDirectory(dir, backend_->SubdirsInDirectory(dir.id));
    EXPECT_EQ(1, access.count());
    EXPECT_EQ(1, AvailableSongs().size());
  }
  backend_->RemoveDirectory(dir);
  restart();
  EXPECT_FALSE(backend_->NetworkRoots().contains(root));

}

TEST_F(CollectionWatcherTest, DailyScanKeepsHealthyRootOnScheduleWhileOtherRootIsOffline) {

  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  for (const QString &name : {u"Local"_s, u"Remote"_s}) {
    const QString root = temp_dir.filePath(name);
    ASSERT_TRUE(QDir().mkdir(root));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, root + u"/01.flac"_s));
    backend_->AddDirectory(root);
    watcher.AddDirectory(backend_->GetAllDirectories().constLast(), {});
  }
  ASSERT_EQ(2, AvailableSongs().size());
  ASSERT_TRUE(QDir(temp_dir.path()).rename(u"Remote"_s, u"Disconnected"_s));
  CollectionWatcherTestAccess::SetLastScanTime(watcher, 0, 1);
  CollectionWatcherTestAccess::SetLastScanTime(watcher, 0, 2);
  QSignalSpy scans(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy seen(&watcher, &CollectionWatcher::UpdateLastSeen);
  CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
  ASSERT_EQ(2, scans.size());
  ASSERT_EQ(1, seen.size());
  EXPECT_EQ(1, seen.first().first().toInt());
  EXPECT_GT(CollectionWatcherTestAccess::LastScanTime(watcher, 1), 0);
  EXPECT_EQ(0, CollectionWatcherTestAccess::LastScanTime(watcher, 2));
  EXPECT_EQ(2, AvailableSongs().size());

  // Only the failed root is still due. A full recovery by the retry timer
  // counts as a successful scan for that root.
  CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
  EXPECT_EQ(3, scans.size());
  EXPECT_EQ(1, seen.size());
  ASSERT_TRUE(QDir(temp_dir.path()).rename(u"Disconnected"_s, u"Remote"_s));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RetryFailedScans"));
  EXPECT_GT(CollectionWatcherTestAccess::LastScanTime(watcher, 2), 0);
  ASSERT_EQ(2, seen.size());
  EXPECT_EQ(2, seen.last().first().toInt());
  EXPECT_EQ(4, scans.size());
  CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
  EXPECT_EQ(4, scans.size());
  EXPECT_EQ(2, AvailableSongs().size());

}

TEST_F(CollectionWatcherTest, PausedManualScansReportChangesCommittedByEarlierRoots) {

  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  for (const QString &name : {u"First"_s, u"Second"_s}) {
    const QString root = temp_dir.filePath(name);
    ASSERT_TRUE(QDir().mkdir(root));
    const QString file = root + u"/01.flac"_s;
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, file));
    MakeReadable(file);
    backend_->AddDirectory(root);
    watcher.AddDirectory(backend_->GetAllDirectories().constLast(), {});
  }
  ASSERT_EQ(2, AvailableSongs().size());
  ASSERT_EQ(1, backend_->FindSongsInDirectory(1).size());
  for (const bool selected : {false, true}) {
    SCOPED_TRACE(selected);
    Song edited = backend_->FindSongsInDirectory(1).first();
    edited.set_title(selected ? u"Selected rescan"_s : u"Full rescan"_s);
    TaggerTagLib tagger;
    ASSERT_TRUE(tagger.WriteFile(edited.url().toLocalFile(), edited, SaveTagsOption::Tags, SaveTagCoverData(), TagID3v2Version::Default).success());

    int scans = 0;
    const auto pause = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, [&]() {
      if (++scans == 2) watcher.SetRescanPaused(true);
    });
    QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
    if (selected) watcher.RescanSongsAsync(backend_->GetAllSongs(), 107);
    else watcher.FullScanAsync(107);
    QCoreApplication::processEvents();
    QObject::disconnect(pause);
    ASSERT_TRUE(watcher.rescan_paused());
    ASSERT_TRUE(finished.isEmpty());
    ASSERT_EQ(edited.title(), backend_->GetSongById(edited.id()).title());

    // A later request can share the resumed scan, but it started after the edit.
    if (!selected) {
      watcher.IncrementalScanAsync(108);
      QCoreApplication::processEvents();
    }
    watcher.SetRescanPaused(false);
    ASSERT_EQ(selected ? 1 : 2, finished.size());
    EXPECT_EQ(107, finished.first().first().toInt());
    EXPECT_TRUE(finished.first().at(1).toString().contains(u"tag changes found for 1 tracks"_s));
    if (!selected) {
      EXPECT_EQ(108, finished.last().first().toInt());
      EXPECT_TRUE(finished.last().at(1).toString().contains(u"tag changes found for 0 tracks"_s));
    }
  }

}

TEST_F(CollectionWatcherTest, PauseDuringScanDiscardsIncompleteChangesAndResumes) {

  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const ScopedCollectionSetting delete_removed(CollectionSettings::kMarkSongsUnavailable, false);
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"01.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  watcher.AddDirectory(backend_->GetAllDirectories().first(), {});
  ASSERT_EQ(1, AvailableSongs().size());
  const Song original = backend_->GetAllSongs().first();
  backend_->IncrementPlayCount(original.id());
  CollectionWatcherTestAccess::SetLastScanTime(watcher, 0);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);
  const QString moved = temp_dir.filePath(u"02.flac"_s);
  QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, [&]() {
    watcher.SetRescanPausedAsync(true);
    ASSERT_TRUE(QFile::rename(filename, moved));
  }, Qt::SingleShotConnection);
  watcher.FullScanAsync(105);
  QCoreApplication::processEvents();
  QCoreApplication::processEvents();
  ASSERT_TRUE(watcher.rescan_paused());
  EXPECT_TRUE(finished.isEmpty());
  EXPECT_EQ(0, CollectionWatcherTestAccess::LastScanTime(watcher));
  ASSERT_EQ(1, AvailableSongs().size());
  backend_->SongPathChanged(original, QFileInfo(moved), original.directory_id());
  watcher.SetRescanPaused(false);
  ASSERT_EQ(1, finished.size());
  EXPECT_EQ(105, finished.first().first().toInt());
  ASSERT_EQ(1, AvailableSongs().size());
  const Song saved = backend_->GetAllSongs().first();
  EXPECT_EQ(original.id(), saved.id());
  EXPECT_EQ(1U, saved.playcount());
  EXPECT_EQ(moved, saved.url().toLocalFile());

}

TEST_F(CollectionWatcherTest, PausedRequestsKeepTheirProgressAndFinishOnce) {

  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"01.flac"_s)));
  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  ConnectWatcherToBackend(&watcher);
  watcher.AddDirectory(backend_->GetAllDirectories().first(), {});
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.size());
  QSignalSpy scans(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy started(&watcher, &CollectionWatcher::ManualScanStarted);
  QSignalSpy finished(&watcher, &CollectionWatcher::ManualScanFinished);

  // The blocking task has started but the watcher hasn't received its
  // queued pause signal yet. A second operation can keep it paused.
  const int task = task_manager_->StartTask(u"Organizing"_s);
  task_manager_->SetTaskBlocksCollectionScans(task);
  watcher.IncrementalScanAsync(101);
  watcher.FullScanAsync(102);
  watcher.RescanSongsAsync(songs, 103);
  QCoreApplication::processEvents();
  watcher.SetRescanPaused(false);
  EXPECT_TRUE(scans.isEmpty());
  EXPECT_TRUE(started.isEmpty());
  EXPECT_TRUE(finished.isEmpty());
  task_manager_->SetTaskFinished(task);
  watcher.SetRescanPaused(false);
  watcher.SetRescanPaused(false);
  EXPECT_EQ(2, scans.size());  // The full rescan covers the update.
  ASSERT_EQ(3, started.size());
  ASSERT_EQ(3, finished.size());
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(101 + i, started.at(i).first().toInt());
    EXPECT_EQ(101 + i, finished.at(i).first().toInt());
    EXPECT_TRUE(finished.at(i).at(1).toString().contains(u"1 files checked"_s));
  }

}

// A song which the scan for the overflow marks unavailable was last seen when the scan started, so it's not expired right away because it was last seen long ago.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanUpdatesLastSeen) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList filenames = QStringList() << u"01.mp3"_s << u"02.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }

  // Without monitoring, the deleted file is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  // The songs were last seen long ago.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
  }

  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"02.mp3"_s)));

  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(song.url().toLocalFile() == temp_dir.filePath(u"02.mp3"_s), song.unavailable()) << song.url().toLocalFile().toStdString();
    EXPECT_GE(song.lastseen(), scan_time) << song.url().toLocalFile().toStdString();
  }

}

// A song which the rescan of a path changed before the overflow marks unavailable was last seen when the scans started too, the path is rescanned before the scan for the overflow.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowUpdatesLastSeenBeforeRescanningChangedPaths) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList filenames = QStringList() << u"01.mp3"_s << u"02.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  // The songs were last seen long ago.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
  }

  // The deletion is reported by the file system watcher, so the directory is queued for rescanning before the overflow.
  FileSystemWatcherInterface *fs_watcher = watcher.findChild<FileSystemWatcherInterface*>();
  ASSERT_TRUE(fs_watcher);
  QSignalSpy spy_path_changed(fs_watcher, &FileSystemWatcherInterface::PathChanged);
  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"02.mp3"_s)));
  ASSERT_TRUE(spy_path_changed.wait(5000));

  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(song.url().toLocalFile() == temp_dir.filePath(u"02.mp3"_s), song.unavailable()) << song.url().toLocalFile().toStdString();
    EXPECT_GE(song.lastseen(), scan_time) << song.url().toLocalFile().toStdString();
  }

}

// A watched directory which didn't exist when the file system watcher overflowed, but was created again before the scan for the overflow, is watched again.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowWatchesDirectoryCreatedAgainBeforeScan) {

  QFile max_queued_events_file(u"/proc/sys/fs/inotify/max_queued_events"_s);
  const int max_queued_events = max_queued_events_file.open(QIODevice::ReadOnly) ? max_queued_events_file.readAll().trimmed().toInt() : -1;
  if (max_queued_events <= 0 || max_queued_events > 100000) {
    GTEST_SKIP() << "Can't overflow the inotify event queue, max_queued_events is" << max_queued_events;
  }

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkdir(u"Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/01.mp3"_s)));
  const QStringList filenames_to_change = QStringList() << temp_dir.filePath(u"a.jpg"_s) << temp_dir.filePath(u"b.jpg"_s);
  for (const QString &filename : filenames_to_change) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // Fill the event queue before the events are read, so the events for deleting the directory are lost.
  // The changes alternate between two files, the kernel only merges an event with the same event before it.
  for (int i = 0; i < max_queued_events; ++i) {
    const QFileDevice::Permissions permissions = (i / 2) % 2 == 0 ? (QFile::ReadOwner | QFile::WriteOwner) : (QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup);
    ASSERT_TRUE(QFile::setPermissions(filenames_to_change.value(i % 2), permissions));
  }
  ASSERT_TRUE(QDir(temp_dir.filePath(u"Album"_s)).removeRecursively());

  // The directory doesn't exist when the overflow is handled, it's created again before the scan for the overflow.
  FileSystemWatcherInterface *fs_watcher = watcher.findChild<FileSystemWatcherInterface*>();
  ASSERT_TRUE(fs_watcher);
  QSignalSpy spy_overflow(fs_watcher, &FileSystemWatcherInterface::Overflow);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(spy_overflow.wait(5000));
  ASSERT_TRUE(root.mkdir(u"Album"_s));

  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  // A file added to the directory created again is found by watching it.
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/02.mp3"_s)));
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  EXPECT_TRUE(filenames.contains(temp_dir.filePath(u"Album/02.mp3"_s)));

}

// A song which the incremental scan on startup marks unavailable is last seen when it became unavailable, so it's not expired right away when Strawberry wasn't started for a long time, for example when the drive with the music isn't mounted yet.
TEST_F(CollectionWatcherTest, StartupScanDoesNotExpireSongsLastSeenLongAgo) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList filenames = QStringList() << u"01.mp3"_s << u"02.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }

  backend_->AddDirectory(temp_dir.path());
  ASSERT_EQ(2, ScanDirectoryToCollection(temp_dir.path()).new_or_updated);
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  // The songs were last seen by a scan long ago, and the subdirectory is rescanned on startup.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET mtime = 0").arg(QLatin1String(CollectionManager::kSubdirsTable))));
  }
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  ASSERT_FALSE(subdirs.isEmpty());

  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"02.mp3"_s)));

  // The incremental scan on startup, with the default expiry of unavailable songs.
  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  QSignalSpy spy_last_seen(&watcher, &CollectionWatcher::UpdateLastSeen);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, subdirs);
  ASSERT_EQ(1, spy_last_seen.count());

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(song.url().toLocalFile() == temp_dir.filePath(u"02.mp3"_s), song.unavailable()) << song.url().toLocalFile().toStdString();
    EXPECT_GE(song.lastseen(), scan_time) << song.url().toLocalFile().toStdString();
  }

}

// The play count of a song played while a scan is running isn't reverted by the scan, which only updates the songs when it's finished, with the songs it read when it started.
TEST_F(CollectionWatcherTest, ScanKeepsPlayCountChangedDuringScan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(u"01.mp3"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  backend_->AddDirectory(temp_dir.path());
  ASSERT_EQ(1, ScanDirectoryToCollection(temp_dir.path()).new_or_updated);
  SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  const int song_id = songs.first().id();
  const QString title = songs.first().title();
  ASSERT_FALSE(title.isEmpty());

  // The song is rescanned with the title from the file, which differs from the collection.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET title = 'Old title', mtime = 0").arg(QLatin1String(CollectionManager::kSongsTable))));
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET mtime = 0").arg(QLatin1String(CollectionManager::kSubdirsTable))));
  }
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  ASSERT_FALSE(subdirs.isEmpty());

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  // The song is played after the scan read it, before the scan updates it.
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, [this, song_id]() { backend_->IncrementPlayCount(song_id); });
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, subdirs);
  ASSERT_EQ(1, spy_new_or_updated.count());

  songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(title, songs.first().title());
  EXPECT_EQ(1U, songs.first().playcount());

}

// After the scan for the overflow, the songs which are available again were last seen now, and the unavailable songs are expired like after the incremental scan.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanUpdatesLastSeenAndExpiresAfterScan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList filenames = QStringList() << u"01.mp3"_s << u"02.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }

  // Without monitoring, the changes are only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const ScopedCollectionSetting expire_unavailable_songs(CollectionSettings::kExpireUnavailableSongs, 1);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  // Like CollectionManager, songs which are restored without changes are marked available again.
  QObject::connect(&watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  // Both songs were unavailable since long ago, 01.mp3 is available again, 02.mp3 is still deleted.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET unavailable = 1, lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
  }
  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"02.mp3"_s)));

  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(temp_dir.filePath(u"01.mp3"_s), songs.first().url().toLocalFile());
  EXPECT_FALSE(songs.first().unavailable());
  EXPECT_GE(songs.first().lastseen(), scan_time);

}

TEST_F(CollectionWatcherTest, UnreadableArtMatchingBestPatternUsesNextPattern) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"02.mp3"_s)));
  // The default patterns are "front" and "cover". Both tracks should use
  // the largest readable cover even when an unrelated image is larger.
  ASSERT_NO_FATAL_FAILURE(WriteFile(temp_dir.filePath(u"front.jpg"_s), QByteArray()));
  QImage cover(16, 16, QImage::Format_RGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(temp_dir.filePath(u"Cover.png"_s), "PNG"));
  ASSERT_TRUE(cover.scaled(8, 8).save(temp_dir.filePath(u"cover-small.png"_s), "PNG"));
  ASSERT_TRUE(cover.scaled(32, 32).save(temp_dir.filePath(u"folder.png"_s), "PNG"));

  const SongList songs = ScanDirectory(temp_dir.path());
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"Cover.png"_s)), song.art_automatic());
    EXPECT_NE(0, song.art_automatic_mtime());
  }

}

TEST_F(CollectionWatcherTest, UnreadableArtMatchingPatternUsesOtherImage) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_NO_FATAL_FAILURE(WriteFile(temp_dir.filePath(u"front-cover.jpg"_s), "Not an image"));
  QImage folder(16, 16, QImage::Format_RGB32);
  folder.fill(Qt::blue);
  ASSERT_TRUE(folder.save(temp_dir.filePath(u"folder.png"_s), "PNG"));
  ASSERT_TRUE(folder.scaled(8, 8).save(temp_dir.filePath(u"back.png"_s), "PNG"));

  const SongList songs = ScanDirectory(temp_dir.path());
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"folder.png"_s)), songs.first().art_automatic());

}

TEST_F(CollectionWatcherTest, ArtPatternMatchesFileNameInOtherNormalizationForm) {

  const QString composed = u"car\u00e1tula"_s;
  const QString decomposed = u"cara\u0301tula"_s;
  const QList<QPair<QString, QString>> patterns_and_filenames = {{composed, decomposed}, {decomposed, composed}};
  for (const auto &[pattern, filename] : patterns_and_filenames) {
    const ScopedCollectionSetting cover_art_patterns(CollectionSettings::kCoverArtPatterns, QStringList{pattern});
    QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
    ASSERT_TRUE(temp_dir.isValid());
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
    const QString cover_filename = temp_dir.filePath(filename + u".png"_s);
    QImage cover(16, 16, QImage::Format_RGB32);
    cover.fill(Qt::red);
    ASSERT_TRUE(cover.save(cover_filename, "PNG"));
    ASSERT_TRUE(cover.scaled(32, 32).save(temp_dir.filePath(u"folder.png"_s), "PNG"));

    const SongList songs = ScanDirectory(temp_dir.path());
    ASSERT_EQ(1, songs.count());
    // Qt lists names in NFC on macOS regardless of their spelling at creation.
    EXPECT_EQ(cover_filename.normalized(QString::NormalizationForm_C), songs.first().art_automatic().toLocalFile().normalized(QString::NormalizationForm_C)) << pattern.toStdString();
  }

}

#ifdef Q_OS_LINUX

// The tests of case-insensitive filesystems run in a case-insensitive directory given by this environment variable.
// CollectionWatcherTest.CaseInsensitiveFilesystem runs them on a case-insensitive tmpfs, mounted in a user and mount namespace, so it doesn't need root.
constexpr char kCaseInsensitiveDirEnv[] = "STRAWBERRY_TEST_CASE_INSENSITIVE_DIR";

class CollectionWatcherCaseInsensitiveTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const QString case_insensitive_path = qEnvironmentVariable(kCaseInsensitiveDirEnv);
    if (case_insensitive_path.isEmpty()) {
      GTEST_SKIP() << "Runs on a case-insensitive filesystem from CollectionWatcherTest.CaseInsensitiveFilesystem.";
    }
    // The files are created in a directory of their own, which is removed afterwards, so nothing else in the directory is changed.
    temp_dir_ = std::make_unique<QTemporaryDir>(case_insensitive_path + u"/strawberry_test-XXXXXX"_s);
    ASSERT_TRUE(temp_dir_->isValid());
    ASSERT_TRUE(QDir().mkpath(temp_dir_->filePath(u"Data/Music/Album"_s)));
    // Make sure the directory really is case-insensitive.
    ASSERT_TRUE(QFileInfo(temp_dir_->filePath(u"DATA/MUSIC/ALBUM"_s)).isDir());
  }

  std::unique_ptr<QTemporaryDir> temp_dir_;
};

// Regression test: the target of the link has another case than the directory, so the canonical path of the target, which keeps its case, was not found in the paths of the directories above the link.
TEST_F(CollectionWatcherCaseInsensitiveTest, LinkToParentDirectoryInOtherCase) {

  const QString collection_path = temp_dir_->filePath(u"Data/Music"_s);
  const QString album_path = collection_path + u"/Album"_s;
  ASSERT_TRUE(QFile::link(temp_dir_->filePath(u"data"_s), album_path + u"/Up"_s));
  ASSERT_TRUE(QFile::link(temp_dir_->filePath(u"data/music/album"_s), album_path + u"/Self"_s));
  ASSERT_TRUE(QFileInfo(album_path + u"/Up"_s).isDir());
  ASSERT_TRUE(QFileInfo(album_path + u"/Self"_s).isDir());

  EXPECT_TRUE(CollectionWatcher::IsInsideLinkToParentDirectory(collection_path, album_path + u"/Up"_s));
  EXPECT_TRUE(CollectionWatcher::IsInsideLinkToParentDirectory(collection_path, album_path + u"/Up/Music/Album"_s));
  EXPECT_TRUE(CollectionWatcher::IsInsideLinkToParentDirectory(collection_path, album_path + u"/Self"_s));
  EXPECT_FALSE(CollectionWatcher::IsInsideLinkToParentDirectory(collection_path, album_path));

}

// Runs the tests of case-insensitive filesystems on a case-insensitive tmpfs, which Linux supports since 6.13, in a user and mount namespace.
TEST(CollectionWatcherCaseInsensitiveFilesystemTest, CaseInsensitiveFilesystem) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString mount_path = temp_dir.filePath(u"case-insensitive"_s);
  ASSERT_TRUE(QDir().mkpath(mount_path));
  // The tmpfs is only mounted in the namespace, so it's gone when the process in it exits.
  // A directory is case-insensitive when it's empty and the casefold flag is set on it.
  const QString script = u"mount -t tmpfs -o casefold tmpfs \"$1\" && mkdir \"$1/music\" && chattr +F \"$1/music\" || exit 77\n"_s
                         u"%1=\"$1/music\" exec \"$2\" --gtest_color=no --gtest_filter=CollectionWatcherCaseInsensitiveTest.*"_s.arg(QLatin1String(kCaseInsensitiveDirEnv));
  QProcess process;
  process.setProcessChannelMode(QProcess::MergedChannels);
  // The tests are run in one process, also when this test is run in shards.
  QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  environment.remove(u"GTEST_TOTAL_SHARDS"_s);
  environment.remove(u"GTEST_SHARD_INDEX"_s);
  environment.remove(u"GTEST_SHARD_STATUS_FILE"_s);
  process.setProcessEnvironment(environment);
  process.start(u"unshare"_s, QStringList() << u"--user"_s << u"--map-root-user"_s << u"--mount"_s << u"sh"_s << u"-c"_s << script << u"sh"_s << mount_path << QCoreApplication::applicationFilePath());
  if (!process.waitForStarted()) {
    GTEST_SKIP() << "unshare is not available.";
  }
  ASSERT_TRUE(process.waitForFinished(60000));
  const QByteArray output = process.readAll();
  // unshare fails when user namespaces are not allowed, and the script exits with 77 when a case-insensitive tmpfs is not supported.
  if (process.exitCode() == 77 || !output.contains("CollectionWatcherCaseInsensitiveTest")) {
    GTEST_SKIP() << "No case-insensitive filesystem: " << output.toStdString();
  }
  EXPECT_EQ(0, process.exitCode()) << output.toStdString();
  EXPECT_TRUE(output.contains("[  PASSED  ] 1 test.")) << output.toStdString();

}

#endif  // Q_OS_LINUX

}  // namespace
