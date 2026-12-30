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

#include <atomic>
#include <functional>
#include <thread>

#include "gtest_include.h"
#include "applicationexittest.h"

#include <QtGlobal>
#include <QByteArray>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QSemaphore>
#include <QThreadPool>
#include <QEvent>
#include <QFile>
#include <QFuture>
#include <QList>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QUuid>
#include <QSqlDatabase>
#include <QSqlQuery>

#ifndef Q_OS_WIN32
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistitem.h"
#include "playlist/songplaylistitem.h"
#include "tagger/taggerclient.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class PlaylistBackendTest : public ::testing::Test {
 protected:
  PlaylistBackendTest()
      : tagger_client_(new TaggerClient()),
        tagger_client_thread_(new QThread()) {
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
  }

  ~PlaylistBackendTest() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  void SetUp() override {

    ASSERT_TRUE(temp_dir_.isValid());
    // The CUE sheets refer to this file, the songs from a CUE sheet are only complete when the file exists.
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir_.filePath(u"album.flac"_s)));
    database_ = make_shared<Database>(make_shared<TaskManager>(), nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, make_shared<TaskManager>(), Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    playlist_backend_ = make_shared<PlaylistBackend>(database_, tagger_client_, collection_backend_);

  }

  void TearDown() override {
    database_->Close();
  }

  // Saves a playlist with a song from a CUE sheet, with the user set data in user_set_data.
  int SaveCueSongPlaylist(const QString &cue_path, const QString &audio_path, QUuid *uuid = nullptr, const Song &user_set_data = Song()) const {

    const int playlist_id = playlist_backend_->CreatePlaylist(u"CUE"_s, QString());
    if (playlist_id == -1) return -1;

    Song song(Song::Source::LocalFile);
    song.Init(u"Saved title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(audio_path));
    song.set_cue_path(cue_path);
    song.set_filetype(Song::FileType::FLAC);
    song.set_valid(true);
    song.MergeUserSetData(user_set_data, false, false);
    song.set_playcount(user_set_data.playcount());
    song.set_rating(user_set_data.rating());

    const PlaylistItemPtr item = make_shared<SongPlaylistItem>(song);
    if (uuid) *uuid = item->uuid();
    PlaylistItemSaveDataList items_save_data;
    items_save_data << item->CreateSaveData();
    playlist_backend_->SavePlaylist(playlist_id, items_save_data, -1, nullptr);

    return playlist_id;

  }

  QTemporaryDir temp_dir_;
  SharedPtr<TaggerClient> tagger_client_;
  QThread *tagger_client_thread_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> collection_backend_;
  SharedPtr<PlaylistBackend> playlist_backend_;
};

TEST_F(PlaylistBackendTest, MissingCollectionTrackDoesNotBecomeAnotherFileAfterRestart) {

  collection_backend_->AddDirectory(temp_dir_.path());
  const CollectionDirectoryList dirs = collection_backend_->GetAllDirectories();
  ASSERT_EQ(1, dirs.size());
  Song song(Song::Source::Collection);
  song.Init(u"Original"_s, u"Artist"_s, u"Album"_s, 180'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"album.flac"_s)));
  song.set_directory_id(dirs.constFirst().id);
  collection_backend_->AddOrUpdateSongs({song});
  const Song original = collection_backend_->GetSongByUrl(song.url());
  ASSERT_TRUE(original.is_valid());
  const int playlist_id = playlist_backend_->CreatePlaylist(u"Saved"_s, QString());
  ASSERT_NE(-1, playlist_id);
  playlist_backend_->SavePlaylist(playlist_id, {PlaylistItem::NewFromSong(original)->CreateSaveData()}, -1, nullptr);
  const SongList initial = playlist_backend_->GetPlaylistSongs(playlist_id);
  ASSERT_EQ(1, initial.size());
  ASSERT_EQ(original.url(), initial.constFirst().url());
  collection_backend_->DeleteSongs({original});

  // Reopen the database without any in-memory record of the deletion.
  database_->Close();
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, make_shared<TaskManager>(), Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  playlist_backend_ = make_shared<PlaylistBackend>(database_, tagger_client_, collection_backend_);
  song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"different.flac"_s)));
  song.set_title(u"Different"_s);
  collection_backend_->AddOrUpdateSongs({song});
  ASSERT_GT(collection_backend_->GetSongByUrl(song.url()).id(), original.id());
  const SongList restored = playlist_backend_->GetPlaylistSongs(playlist_id);
  ASSERT_EQ(1, restored.size());
  EXPECT_TRUE(restored.constFirst().url().isEmpty());

}

TEST_F(PlaylistBackendTest, RestoresCueData) {

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const QString audio_path = temp_dir_.filePath(u"album.flac"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  const int playlist_id = SaveCueSongPlaylist(cue_path, audio_path);
  ASSERT_NE(-1, playlist_id);

  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(playlist_id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"CUE title"_s, items.first()->EffectiveMetadata().title());

  const SongList songs = playlist_backend_->GetPlaylistSongs(playlist_id);
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(u"CUE title"_s, songs.first().title());

}

TEST_F(PlaylistBackendTest, CancelledCueRestoreStopsAtNextItem) {

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const QString audio_path = temp_dir_.filePath(u"album.flac"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  const int playlist_id = SaveCueSongPlaylist(cue_path, audio_path);
  ASSERT_NE(-1, playlist_id);
  const PlaylistItemPtr item = playlist_backend_->ReadPlaylistItems(playlist_id).value(0);
  ASSERT_TRUE(item);

  PlaylistItemPtrList items;
  for (int i = 0; i < 3; ++i) {
    items << PlaylistItem::NewFromSong(item->OriginalMetadata());
  }

  // It's cancelled after the first item is restored.
  playlist_backend_->RestoreCueData(items, [&items]() { return items.first()->EffectiveMetadata().title() == u"CUE title"_s; });
  EXPECT_EQ(u"CUE title"_s, items.value(0)->EffectiveMetadata().title());
  EXPECT_EQ(u"Saved title"_s, items.value(1)->EffectiveMetadata().title());
  EXPECT_EQ(u"Saved title"_s, items.value(2)->EffectiveMetadata().title());

}

TEST_F(PlaylistBackendTest, MissingCueSheetIsOnlyTriedOnce) {

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const int playlist_id = SaveCueSongPlaylist(cue_path, temp_dir_.filePath(u"album.flac"_s));
  ASSERT_NE(-1, playlist_id);
  const PlaylistItemPtr item = playlist_backend_->ReadPlaylistItems(playlist_id).value(0);
  ASSERT_TRUE(item);

  PlaylistItemPtrList items;
  for (int i = 0; i < 2; ++i) {
    items << PlaylistItem::NewFromSong(item->OriginalMetadata());
  }

  // The CUE sheet is created after the first item, so it would be used for the second item if it was tried again.
  int checks = 0;
  playlist_backend_->RestoreCueData(items, [&checks, &cue_path]() {
    if (++checks == 2) {
      QFile cue_file(cue_path);
      EXPECT_TRUE(cue_file.open(QIODevice::WriteOnly));
      cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
    }
    return false;
  });
  EXPECT_EQ(2, checks);
  EXPECT_EQ(u"Saved title"_s, items.value(0)->EffectiveMetadata().title());
  EXPECT_EQ(u"Saved title"_s, items.value(1)->EffectiveMetadata().title());

  // It's read when the playlist is restored the next time.
  playlist_backend_->RestoreCueData(items);
  EXPECT_EQ(u"CUE title"_s, items.value(0)->EffectiveMetadata().title());

}

TEST_F(PlaylistBackendTest, RestoredCueItemStaysFileWhenInCollection) {

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const QString audio_path = temp_dir_.filePath(u"album.flac"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  const int playlist_id = SaveCueSongPlaylist(cue_path, audio_path);
  ASSERT_NE(-1, playlist_id);

  collection_backend_->AddDirectory(temp_dir_.path());
  Song collection_song(Song::Source::Collection);
  collection_song.Init(u"CUE title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
  collection_song.set_url(QUrl::fromLocalFile(audio_path));
  collection_song.set_cue_path(cue_path);
  collection_song.set_directory_id(1);
  collection_song.set_filetype(Song::FileType::FLAC);
  collection_song.set_mtime(1);
  collection_song.set_ctime(1);
  collection_song.set_filesize(1);
  collection_song.set_valid(true);
  collection_backend_->AddOrUpdateSongs(SongList() << collection_song);
  ASSERT_TRUE(collection_backend_->GetSongByUrl(QUrl::fromLocalFile(audio_path), 0).is_valid());

  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(playlist_id);
  ASSERT_EQ(1, items.count());
  const PlaylistItemPtr item = items.first();
  EXPECT_EQ(Song::Source::LocalFile, item->source());
  const Song song = item->EffectiveMetadata();
  EXPECT_EQ(u"CUE title"_s, song.title());
  EXPECT_EQ(cue_path, song.cue_path());
  EXPECT_EQ(Song::Source::LocalFile, song.source());
  EXPECT_EQ(-1, song.id());

}

TEST_F(PlaylistBackendTest, SavedCueItemWithCollectionSongIsRestoredAsFile) {

  // The CUE sheet doesn't exist.
  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);

  const PlaylistItemPtr item = PlaylistItem::NewFromSource(Song::Source::LocalFile);
  Song collection_song(Song::Source::Collection);
  collection_song.Init(u"Saved title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
  collection_song.set_id(10);
  collection_song.set_directory_id(1);
  collection_song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"album.flac"_s)));
  collection_song.set_cue_path(cue_path);
  collection_song.set_filetype(Song::FileType::FLAC);
  collection_song.set_valid(true);
  item->SetOriginalMetadata(collection_song);

  const int playlist_id = playlist_backend_->CreatePlaylist(u"CUE"_s, QString());
  ASSERT_NE(-1, playlist_id);
  playlist_backend_->SavePlaylist(playlist_id, PlaylistItemSaveDataList() << item->CreateSaveData(), -1, nullptr);

  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(playlist_id);
  ASSERT_EQ(1, items.count());
  const Song song = items.first()->EffectiveMetadata();
  EXPECT_EQ(u"Saved title"_s, song.title());
  EXPECT_EQ(cue_path, song.cue_path());
  EXPECT_EQ(Song::Source::LocalFile, song.source());
  EXPECT_EQ(-1, song.id());
  EXPECT_EQ(-1, song.directory_id());
  EXPECT_EQ(Song::Source::LocalFile, items.first()->Copy()->source());

}

TEST_F(PlaylistBackendTest, RestoresBothSectionsOfOneFileInPlaylistOrder) {

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const QString audio_path = temp_dir_.filePath(u"album.flac"_s);
  QFile sheet(cue_path);
  ASSERT_TRUE(sheet.open(QIODevice::WriteOnly));
  sheet.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n"
              "  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:01:00\n");
  sheet.close();
  const int id = SaveCueSongPlaylist(cue_path, audio_path);
  ASSERT_NE(-1, id);
  const auto rows = playlist_backend_->ReadPlaylistItems(id);
  ASSERT_EQ(1, rows.size());
  Song second = rows.first()->OriginalMetadata();
  second.set_beginning_nanosec(1'000'000'000LL);
  const auto second_item = PlaylistItem::NewFromSong(second);
  playlist_backend_->SavePlaylist(id, {second_item->CreateSaveData(), rows.first()->CreateSaveData()}, -1, nullptr);

  const auto items = playlist_backend_->GetPlaylistItems(id);
  ASSERT_EQ(2, items.size());
  EXPECT_EQ(second_item->uuid(), items.first()->uuid());
  EXPECT_EQ(u"Second"_s, items.first()->EffectiveMetadata().title());
  EXPECT_EQ(1'000'000'000LL, items.first()->EffectiveMetadata().beginning_nanosec());
  EXPECT_EQ(rows.first()->uuid(), items.last()->uuid());
  EXPECT_EQ(u"First"_s, items.last()->EffectiveMetadata().title());
  EXPECT_EQ(1'000'000'000LL, items.last()->EffectiveMetadata().end_nanosec());

}

TEST_F(PlaylistBackendTest, CueDataIsRestoredBeforeApplicationIsDestroyed) {

  if (!ApplicationExitTest::RunInChild()) return;
  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  QFile sheet(cue_path);
  ASSERT_TRUE(sheet.open(QIODevice::WriteOnly));
  sheet.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  sheet.close();
  const int id = SaveCueSongPlaylist(cue_path, temp_dir_.filePath(u"album.flac"_s));
  ASSERT_NE(-1, id);
  PlaylistItemPtrList items = playlist_backend_->ReadPlaylistItems(id);
  ASSERT_EQ(1, items.size());

  QSemaphore started;
  std::atomic_bool restored = false;
  PlaylistBackend::FileThreadPool()->start([this, &items, &started, &restored]() {
    started.release();
    const QDeadlineTimer deadline(500);
    while (QCoreApplication::instance() && !deadline.hasExpired()) QThread::msleep(1);
    if (!QCoreApplication::instance()) return;
    playlist_backend_->RestoreCueData(items);
    restored = items.first()->EffectiveMetadata().title() == u"CUE title"_s;
  });
  started.acquire();
  QCoreApplication::instance()->~QCoreApplication();
  ApplicationExitTest::Finish(restored);

}

// Regression test: the restored item was replaced with a new item, which got a new ID, so the whole playlist was saved again every time it was loaded, and the play statistics, the rating and the cover set by the user were lost.
TEST_F(PlaylistBackendTest, RestoredCueItemKeepsIdAndUserSetData) {

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const QString audio_path = temp_dir_.filePath(u"album.flac"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  Song user_set_data;
  user_set_data.set_playcount(5);
  user_set_data.set_skipcount(2);
  user_set_data.set_lastplayed(1'700'000'000);
  user_set_data.set_rating(0.8F);
  user_set_data.set_art_manual(QUrl::fromLocalFile(temp_dir_.filePath(u"cover.jpg"_s)));
  QUuid uuid;
  const int playlist_id = SaveCueSongPlaylist(cue_path, audio_path, &uuid, user_set_data);
  ASSERT_NE(-1, playlist_id);
  ASSERT_FALSE(uuid.isNull());

  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(playlist_id);
  ASSERT_EQ(1, items.count());
  const PlaylistItemPtr item = items.first();
  EXPECT_EQ(uuid, item->uuid());
  EXPECT_FALSE(item->uuid_generated());

  const Song song = item->EffectiveMetadata();
  EXPECT_EQ(u"CUE title"_s, song.title());
  EXPECT_EQ(cue_path, song.cue_path());
  EXPECT_EQ(5, song.playcount());
  EXPECT_EQ(2, song.skipcount());
  EXPECT_EQ(1'700'000'000, song.lastplayed());
  EXPECT_FLOAT_EQ(0.8F, song.rating());
  EXPECT_EQ(user_set_data.art_manual(), song.art_manual());

}

// Regression test: a saved play count of 0 and a saved rating of 0 or not set were replaced with the ones of the audio file, which all the tracks of the CUE sheet share.
TEST_F(PlaylistBackendTest, RestoredCueItemKeepsZeroPlaycountAndRating) {

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const QString audio_path = temp_dir_.filePath(u"album.flac"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  // The copy of the resource file is read-only.
  ASSERT_TRUE(QFile::setPermissions(audio_path, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
  ASSERT_TRUE(tagger_client_->SaveSongPlaycountBlocking(audio_path, 7).success());
  ASSERT_TRUE(tagger_client_->SaveSongRatingBlocking(audio_path, 0.6F).success());
  Song file_song;
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(audio_path, &file_song).success());
  ASSERT_EQ(7, file_song.playcount());
  ASSERT_FLOAT_EQ(0.6F, file_song.rating());

  Song user_set_data;
  user_set_data.set_playcount(0);
  user_set_data.set_rating(0.0F);
  const int playlist_id = SaveCueSongPlaylist(cue_path, audio_path, nullptr, user_set_data);
  ASSERT_NE(-1, playlist_id);

  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(playlist_id);
  ASSERT_EQ(1, items.count());
  const Song song = items.first()->EffectiveMetadata();
  EXPECT_EQ(u"CUE title"_s, song.title());
  EXPECT_EQ(0, song.playcount());
  // A rating of 0 is saved as not set.
  EXPECT_FLOAT_EQ(-1.0F, song.rating());

}

// A missing sheet or track used to replace each saved track with the full recording.
TEST_F(PlaylistBackendTest, RestoredCueItemsKeepSavedDataWithoutCueTrack) {

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const QUrl audio_url = QUrl::fromLocalFile(temp_dir_.filePath(u"album.flac"_s));
  const int playlist_id = playlist_backend_->CreatePlaylist(u"CUE"_s, QString());
  ASSERT_NE(-1, playlist_id);
  PlaylistItemSaveDataList items_save_data;
  for (int i = 0; i < 2; ++i) {
    Song song(Song::Source::LocalFile);
    song.Init(u"Saved title "_s + QString::number(i), u"Saved artist"_s, u"Saved album"_s, i * 100'000'000LL, (i + 1) * 100'000'000LL);
    song.set_composer(u"CUE composer"_s);
    song.set_track(i + 1);
    song.set_url(audio_url);
    song.set_cue_path(cue_path);
    song.set_filetype(Song::FileType::FLAC);
    items_save_data << make_shared<SongPlaylistItem>(song)->CreateSaveData();
  }
  playlist_backend_->SavePlaylist(playlist_id, items_save_data, -1, nullptr);

  const auto expect_saved_song = [&cue_path, &audio_url](const Song &song, const int i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(u"Saved title "_s + QString::number(i), song.title());
    EXPECT_EQ(u"CUE composer"_s, song.composer());
    EXPECT_EQ(u"Saved artist"_s, song.artist());
    EXPECT_EQ(u"Saved album"_s, song.album());
    EXPECT_EQ(i + 1, song.track());
    EXPECT_EQ(i * 100'000'000LL, song.beginning_nanosec());
    EXPECT_EQ(100'000'000LL, song.length_nanosec());
    EXPECT_EQ(audio_url, song.url());
    EXPECT_EQ(cue_path, song.cue_path());
  };

  // The CUE sheet doesn't exist.
  ASSERT_FALSE(QFile::exists(cue_path));
  SongList songs = playlist_backend_->GetPlaylistSongs(playlist_id);
  ASSERT_EQ(2, songs.count());
  expect_saved_song(songs[0], 0);
  expect_saved_song(songs[1], 1);

  // The CUE sheet only has the first track.
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  songs = playlist_backend_->GetPlaylistSongs(playlist_id);
  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"CUE title"_s, songs[0].title());
  expect_saved_song(songs[1], 1);

}

#ifndef Q_OS_WIN32

// Regression test: the CUE sheets were read while the database mutex was held, so other threads, also the GUI thread, waited for the files to be read.
TEST_F(PlaylistBackendTest, CueDataIsRestoredWithoutDatabaseMutex) {

  // The CUE sheet is a FIFO, opening it for reading waits until it's opened for writing, so the test can check the mutex while the CUE sheet is read.
  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  const QString audio_path = temp_dir_.filePath(u"album.flac"_s);
  const QByteArray cue_path_data = QFile::encodeName(cue_path);
  ASSERT_EQ(0, mkfifo(cue_path_data.constData(), 0600));
  const int playlist_id = SaveCueSongPlaylist(cue_path, audio_path);
  ASSERT_NE(-1, playlist_id);

  std::atomic<bool> items_returned = false;
  std::atomic<bool> mutex_locked = false;
  std::thread cue_writer([this, &cue_path_data, &items_returned, &mutex_locked]() {
    // Opening for writing returns when the playlist backend has opened the CUE sheet for reading.
    const int fd = open(cue_path_data.constData(), O_WRONLY);
    if (fd < 0) return;
    // The test opened the CUE sheet for reading, since the playlist backend didn't.
    if (items_returned) {
      close(fd);
      return;
    }
    if (database_->Mutex()->tryLock(2000)) {
      mutex_locked = true;
      database_->Mutex()->unlock();
    }
    const QByteArray cue_data = "FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n";
    const ssize_t written = write(fd, cue_data.constData(), static_cast<size_t>(cue_data.size()));
    Q_UNUSED(written);
    close(fd);
  });

  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(playlist_id);

  // When the playlist backend didn't open the CUE sheet, the writer waits for a reader, so it's opened for reading here, and the test fails instead of hanging.
  items_returned = true;
  const int fd = open(cue_path_data.constData(), O_RDONLY | O_NONBLOCK);
  cue_writer.join();
  if (fd >= 0) close(fd);

  EXPECT_TRUE(mutex_locked);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"CUE title"_s, items.first()->EffectiveMetadata().title());

}

#endif  // Q_OS_WIN32

// Returns the save data of an item with a stream, and its UUID as it's saved.
PlaylistItemSaveDataList MakeSaveData(const QString &title, QString *uuid) {

  Song song(Song::Source::Stream);
  song.Init(title, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"http://example.com/"_s + title));
  const PlaylistItemPtr item = PlaylistItem::NewFromSong(song);
  *uuid = item->uuid().toString(QUuid::WithoutBraces);
  return PlaylistItemSaveDataList() << item->CreateSaveData();

}

QStringList SavedUuids(const QSqlDatabase &db, const int playlist_id) {

  QStringList uuids;
  QSqlQuery q(db);
  q.prepare(u"SELECT uuid FROM playlist_items WHERE playlist = :playlist ORDER BY ROWID"_s);
  q.bindValue(u":playlist"_s, playlist_id);
  EXPECT_TRUE(q.exec());
  while (q.next()) uuids << q.value(0).toString();
  return uuids;

}

// Regression test: when the changes of a playlist could not be committed, like when the disk is full, they were rolled back without an error.
TEST_F(PlaylistBackendTest, FailedCommitIsReported) {

  const int playlist_id = playlist_backend_->CreatePlaylist(u"Playlist"_s, QString());
  ASSERT_NE(-1, playlist_id);
  QString saved_uuid;
  const PlaylistItemSaveDataList saved_items = MakeSaveData(u"Saved"_s, &saved_uuid);
  playlist_backend_->SavePlaylist(playlist_id, saved_items, -1, nullptr);

  QSignalSpy error_spy(&*database_, &Database::Error);
  QSqlDatabase db(database_->Connect());
  ASSERT_EQ(QStringList() << saved_uuid, SavedUuids(db, playlist_id));

  // Each change adds a row violating a foreign key which is only checked by the commit, so the queries succeed and the commit fails.
  const QStringList queries = QStringList() << u"PRAGMA foreign_keys = ON"_s
                                            << u"CREATE TABLE test_parent (id INTEGER PRIMARY KEY)"_s
                                            << u"CREATE TABLE test_child (parent_id INTEGER REFERENCES test_parent (id) DEFERRABLE INITIALLY DEFERRED)"_s
                                            << u"CREATE TRIGGER test_update_items AFTER UPDATE ON playlist_items BEGIN INSERT INTO test_child VALUES (1); END"_s
                                            << u"CREATE TRIGGER test_update AFTER UPDATE ON playlists BEGIN INSERT INTO test_child VALUES (1); END"_s
                                            << u"CREATE TRIGGER test_delete AFTER DELETE ON playlists BEGIN INSERT INTO test_child VALUES (1); END"_s;
  for (const QString &query : queries) {
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(query)) << query.toStdString();
  }

  QString other_uuid;
  const PlaylistItemSaveDataList other_items = MakeSaveData(u"Other"_s, &other_uuid);
  const QList<std::function<void()>> changes = QList<std::function<void()>>()
    << [&]() { playlist_backend_->SavePlaylist(playlist_id, other_items, -1, nullptr); }
    << [&]() { playlist_backend_->SavePlaylistItems(playlist_id, saved_items); }
    << [&]() { playlist_backend_->SetPlaylistOrder(QList<int>() << playlist_id, QList<int>()); }
    << [&]() { playlist_backend_->SetPlaylistUiPath(playlist_id, u"Folder"_s); }
    << [&]() { playlist_backend_->RemovePlaylist(playlist_id); };
  for (int i = 0; i < changes.count(); ++i) {
    SCOPED_TRACE(i);
    error_spy.clear();
    changes[i]();
    ASSERT_EQ(1, error_spy.count());
    EXPECT_TRUE(error_spy.first().first().toString().contains(u"FOREIGN KEY"_s)) << error_spy.first().first().toString().toStdString();
    // The change was rolled back.
    EXPECT_EQ(QStringList() << saved_uuid, SavedUuids(db, playlist_id));
    EXPECT_EQ(playlist_id, playlist_backend_->GetPlaylist(playlist_id).id);
  }

}

// When the transaction can't be started, the playlist is not changed, the items would be deleted and inserted without a transaction.
TEST_F(PlaylistBackendTest, FailedTransactionStartIsReported) {

  const int playlist_id = playlist_backend_->CreatePlaylist(u"Playlist"_s, QString());
  ASSERT_NE(-1, playlist_id);
  QString saved_uuid;
  playlist_backend_->SavePlaylist(playlist_id, MakeSaveData(u"Saved"_s, &saved_uuid), -1, nullptr);

  // A transaction which is already open on the same connection makes starting another one fail.
  QSignalSpy error_spy(&*database_, &Database::Error);
  QSqlDatabase db(database_->Connect());
  ASSERT_TRUE(db.transaction());
  QString other_uuid;
  playlist_backend_->SavePlaylist(playlist_id, MakeSaveData(u"Other"_s, &other_uuid), -1, nullptr);
  EXPECT_EQ(1, error_spy.count());
  EXPECT_EQ(QStringList() << saved_uuid, SavedUuids(db, playlist_id));
  EXPECT_TRUE(db.rollback());

}

// Regression test: songs deleted from the collection were returned as empty songs, so saving a playlist which isn't open to a file added empty entries.
TEST_F(PlaylistBackendTest, ExportOmitsDeletedCollectionSongsButKeepsUnavailableSongs) {

  collection_backend_->AddDirectory(temp_dir_.path());
  SongList collection_songs;
  for (const QString &title : {u"Deleted"_s, u"Unavailable"_s, u"Kept"_s}) {
    Song song(Song::Source::Collection);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_directory_id(1);
    song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(title + u".mp3"_s)));
    song.set_filetype(Song::FileType::MPEG);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    collection_songs << song;
  }
  collection_backend_->AddOrUpdateSongs(collection_songs);

  PlaylistItemSaveDataList items_save_data;
  SongList deleted_songs;
  SongList unavailable_songs;
  const SongList saved_songs = collection_backend_->GetAllSongs();
  for (const Song &song : saved_songs) {
    const PlaylistItemPtr item = PlaylistItem::NewFromSong(song);
    ASSERT_EQ(Song::Source::Collection, item->source());
    items_save_data << item->CreateSaveData();
    if (song.title() == "Deleted"_L1) deleted_songs << song;
    if (song.title() == "Unavailable"_L1) unavailable_songs << song;
  }
  ASSERT_EQ(3, items_save_data.count());
  QString stream_uuid;
  items_save_data << MakeSaveData(u"Stream"_s, &stream_uuid);

  const int playlist_id = playlist_backend_->CreatePlaylist(u"Playlist"_s, QString());
  ASSERT_NE(-1, playlist_id);
  playlist_backend_->SavePlaylist(playlist_id, items_save_data, -1, nullptr);
  ASSERT_EQ(4, playlist_backend_->GetPlaylistSongs(playlist_id).count());

  ASSERT_EQ(1, deleted_songs.count());
  ASSERT_EQ(1, unavailable_songs.count());
  collection_backend_->DeleteSongs(deleted_songs);
  collection_backend_->MarkSongsUnavailable(unavailable_songs);

  const QFuture<SongList> exported = playlist_backend_->GetPlaylistSongsAsync(playlist_id);
  QCoreApplication::sendPostedEvents(&*playlist_backend_, QEvent::MetaCall);
  ASSERT_TRUE(exported.isFinished());
  ASSERT_EQ(1, exported.resultCount());
  QStringList titles;
  const SongList songs = exported.result();
  for (const Song &song : songs) {
    EXPECT_FALSE(song.url().isEmpty());
    titles << song.title();
  }
  // A song which is only unavailable, like when the drive isn't mounted, is kept.
  EXPECT_EQ(QStringList() << u"Unavailable"_s << u"Kept"_s << u"Stream"_s, titles);

}

// Regression test: a playlist which could not be read from the database was the same as a playlist without items, also when reading failed after some of the items.
TEST_F(PlaylistBackendTest, FailedReadIsReported) {

  const int playlist_id = playlist_backend_->CreatePlaylist(u"Playlist"_s, QString());
  ASSERT_NE(-1, playlist_id);
  PlaylistItemSaveDataList items_save_data;
  for (const QString &title : {u"First"_s, u"Second"_s}) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"http://example.com/"_s + title));
    items_save_data << make_shared<SongPlaylistItem>(song)->CreateSaveData();
  }
  playlist_backend_->SavePlaylist(playlist_id, items_save_data, -1, nullptr);

  bool success = false;
  EXPECT_EQ(2, playlist_backend_->GetPlaylistItems(playlist_id, &success).count());
  EXPECT_TRUE(success);
  success = false;
  EXPECT_EQ(2, playlist_backend_->GetPlaylistSongs(playlist_id, &success).count());
  EXPECT_TRUE(success);
  success = false;
  EXPECT_EQ(playlist_id, playlist_backend_->GetPlaylist(playlist_id, &success).id);
  EXPECT_TRUE(success);

  // A playlist which doesn't exist is not an error.
  success = false;
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(playlist_id + 1, &success).isEmpty());
  EXPECT_TRUE(success);
  success = false;
  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(playlist_id + 1, &success).id);
  EXPECT_TRUE(success);

  const auto exec = [this](const QString &statement) {
    QSqlDatabase db(database_->Connect());
    QSqlQuery query(db);
    return query.exec(statement);
  };

  // The title of the second item can't be read, abs() fails for the lowest integer.
  // Ensure SQLite returns the first item before it encounters the error.
  ASSERT_TRUE(exec(u"DROP INDEX IF EXISTS idx_playlist_items_playlist_uuid"_s));
  ASSERT_TRUE(exec(u"ALTER TABLE playlist_items RENAME COLUMN title TO saved_title"_s));
  ASSERT_TRUE(exec(u"ALTER TABLE playlist_items ADD COLUMN title TEXT AS (abs(-9223372036854775807 - (saved_title = 'Second'))) VIRTUAL"_s));
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery query(db);
    query.setForwardOnly(true);
    ASSERT_TRUE(query.exec(u"SELECT title FROM playlist_items ORDER BY ROWID"_s));
    ASSERT_TRUE(query.next());
    ASSERT_FALSE(query.next());
  }
  QSignalSpy errors(&*database_, &Database::Error);
  success = true;
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(playlist_id, &success).isEmpty());
  EXPECT_FALSE(success);
  EXPECT_FALSE(errors.isEmpty());

  errors.clear();
  const QFuture<SongList> exported = playlist_backend_->GetPlaylistSongsAsync(playlist_id);
  QCoreApplication::sendPostedEvents(&*playlist_backend_, QEvent::MetaCall);
  ASSERT_TRUE(exported.isFinished());
  EXPECT_EQ(0, exported.resultCount());
  EXPECT_FALSE(errors.isEmpty());

  ASSERT_TRUE(exec(u"ALTER TABLE playlist_items RENAME TO hidden_playlist_items"_s));
  success = true;
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(playlist_id, &success).isEmpty());
  EXPECT_FALSE(success);
  success = true;
  EXPECT_TRUE(playlist_backend_->GetPlaylistSongs(playlist_id, &success).isEmpty());
  EXPECT_FALSE(success);

  ASSERT_TRUE(exec(u"ALTER TABLE playlists RENAME TO hidden_playlists"_s));
  success = true;
  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(playlist_id, &success).id);
  EXPECT_FALSE(success);

}

TEST_F(PlaylistBackendTest, FailedReplacementPreservesSavedItemsAndLastPlayed) {

  const int id = playlist_backend_->CreatePlaylist(u"Saved"_s, QString());
  ASSERT_NE(-1, id);
  QString saved_uuid;
  playlist_backend_->SavePlaylist(id, MakeSaveData(u"Saved"_s, &saved_uuid), 0, nullptr);

  QSqlDatabase db(database_->Connect());
  QSqlQuery q(db);
  ASSERT_TRUE(q.exec(u"CREATE TRIGGER reject_second BEFORE INSERT ON playlist_items WHEN NEW.title = 'Second' BEGIN SELECT RAISE(ABORT, 'save interrupted'); END"_s));
  QSignalSpy errors(&*database_, &Database::Error);
  QString uuid;
  PlaylistItemSaveDataList other = MakeSaveData(u"First"_s, &uuid);
  other << MakeSaveData(u"Second"_s, &uuid);
  playlist_backend_->SavePlaylist(id, other, 1, nullptr);
  EXPECT_FALSE(errors.isEmpty());
  EXPECT_EQ(QStringList{saved_uuid}, SavedUuids(db, id));
  EXPECT_EQ(0, playlist_backend_->GetPlaylist(id).last_played);

}

TEST_F(PlaylistBackendTest, QueuedExportRunsAfterSaveAndBeforeRemoval) {

  const int id = playlist_backend_->CreatePlaylist(u"Saved"_s, QString());
  ASSERT_NE(-1, id);
  const QFuture<SongList> empty = playlist_backend_->GetPlaylistSongsAsync(id);
  QString uuid;
  playlist_backend_->SavePlaylistAsync(id, MakeSaveData(u"New"_s, &uuid), 0, nullptr);
  const QFuture<SongList> exported = playlist_backend_->GetPlaylistSongsAsync(id);
  playlist_backend_->RemovePlaylistAsync(id);
  const QFuture<SongList> removed = playlist_backend_->GetPlaylistSongsAsync(id);
  QCoreApplication::sendPostedEvents(&*playlist_backend_, QEvent::MetaCall);

  ASSERT_TRUE(empty.isFinished());
  ASSERT_EQ(1, empty.resultCount());
  EXPECT_TRUE(empty.result().isEmpty());
  ASSERT_TRUE(exported.isFinished());
  ASSERT_EQ(1, exported.resultCount());
  const SongList songs = exported.result();
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(u"New"_s, songs.constFirst().title());
  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  ASSERT_TRUE(removed.isFinished());
  EXPECT_EQ(0, removed.resultCount());

}

TEST_F(PlaylistBackendTest, DestroyingBackendCancelsPendingExport) {

  const int id = playlist_backend_->CreatePlaylist(u"Saved"_s, QString());
  ASSERT_NE(-1, id);
  const QFuture<SongList> exported = playlist_backend_->GetPlaylistSongsAsync(id);
  playlist_backend_.reset();
  EXPECT_TRUE(exported.isFinished());
  EXPECT_TRUE(exported.isCanceled());
  EXPECT_EQ(0, exported.resultCount());

}

TEST_F(PlaylistBackendTest, FailedRemovalKeepsNonFavoriteAccessibleOnRestart) {

  const int id = playlist_backend_->CreatePlaylist(u"Saved"_s, QString());
  ASSERT_NE(-1, id);
  QString uuid;
  playlist_backend_->SavePlaylist(id, MakeSaveData(u"Saved"_s, &uuid), -1, nullptr);
  QSqlDatabase db(database_->Connect());
  QSqlQuery q(db);
  ASSERT_TRUE(q.exec(u"CREATE TRIGGER reject_delete BEFORE DELETE ON playlists BEGIN SELECT RAISE(ABORT, 'Delete failed'); END"_s));
  QSignalSpy errors(&*database_, &Database::Error);

  // Saving the tab order can run before the queued deletion or after it fails.
  playlist_backend_->RemovePlaylistAsync(id);
  playlist_backend_->SetPlaylistOrder({}, {id});
  QCoreApplication::sendPostedEvents(&*playlist_backend_, QEvent::MetaCall);
  ASSERT_GT(errors.count(), 0);
  playlist_backend_->SetPlaylistOrder({}, {id});

  const PlaylistBackend::PlaylistList open = playlist_backend_->GetAllOpenPlaylists();
  ASSERT_EQ(1, open.size());
  EXPECT_EQ(id, open.first().id);
  EXPECT_FALSE(open.first().favorite);
  EXPECT_EQ(QStringList() << uuid, SavedUuids(db, id));

}

TEST_F(PlaylistBackendTest, FavoriteWriteReportsMissingPlaylist) {

  const int id = playlist_backend_->CreatePlaylist(u"Removed"_s, QString());
  ASSERT_NE(-1, id);
  playlist_backend_->RemovePlaylist(id);
  QSignalSpy errors(&*database_, &Database::Error);
  EXPECT_FALSE(playlist_backend_->FavoritePlaylist(id, true));
  EXPECT_EQ(1, errors.count());

}

TEST_F(PlaylistBackendTest, AlbumPreviewsDoNotOccupySavedPositionsOrCloseUnreadPlaylists) {

  const int first = playlist_backend_->CreatePlaylist(u"First"_s, QString());
  const int second = playlist_backend_->CreatePlaylist(u"Second"_s, QString());
  const int unread = playlist_backend_->CreatePlaylist(u"Unread"_s, QString());
  ASSERT_NE(-1, first);
  ASSERT_NE(-1, second);
  ASSERT_NE(-1, unread);
  ASSERT_TRUE(playlist_backend_->FavoritePlaylist(first, true));
  playlist_backend_->SetPlaylistOrder({first, second, unread}, {});
  playlist_backend_->SetPlaylistOrder({-2, second, -3}, {-4, first});

  QSqlQuery q(database_->Connect());
  ASSERT_TRUE(q.exec(u"SELECT ui_order FROM playlists ORDER BY ROWID"_s));
  ASSERT_TRUE(q.next());
  EXPECT_EQ(-1, q.value(0).toInt());
  ASSERT_TRUE(q.next());
  EXPECT_EQ(0, q.value(0).toInt());
  ASSERT_TRUE(q.next());
  EXPECT_EQ(2, q.value(0).toInt());
  EXPECT_FALSE(q.next());

}

}  // namespace
