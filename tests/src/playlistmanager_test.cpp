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

#include <algorithm>
#include <functional>
#include <memory>
#include <tuple>

#include "gtest_include.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QAction>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QList>
#include <QMessageBox>
#include <QMimeData>
#include <QModelIndex>
#include <QMutexLocker>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QScrollBar>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QUndoCommand>
#include <QUndoStack>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "constants/playlistsettings.h"
#include "constants/timeconstants.h"
#include "core/database.h"
#include "core/mimedata.h"
#include "core/settings.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/currentalbumcoverloader.h"
#include "dialogs/saveplaylistsdialog.h"
#include "playlist/playlist.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistcontainer.h"
#include "playlist/playlistheader.h"
#include "playlist/playlistitem.h"
#include "playlist/playlistmanager.h"
#include "playlistparsers/playlistparser.h"
#include "smartplaylists/playlistgenerator.h"
#include "smartplaylists/playlistquerygenerator.h"
#include "playlist/playlistsequence.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlisttabbar.h"
#include "playlist/playlistview.h"
#include "queue/queue.h"
#include "playlist/songloaderinserter.h"
#include "tagger/taggerclient.h"
#include "mock_settingsprovider.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class PlaylistManagerTest : public ::testing::Test {
 protected:
  PlaylistManagerTest()
      : tagger_client_(new TaggerClient()),
        tagger_client_thread_(new QThread()),
        sequence_(nullptr, new DummySettingsProvider) {
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
  }

  ~PlaylistManagerTest() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  void SetUp() override {

    ASSERT_TRUE(temp_dir_.isValid());

    // A file database rather than a MemoryDatabase, since the playlists are restored from another thread, and each thread gets its own connection.
    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    playlist_backend_ = make_shared<PlaylistBackend>(database_, tagger_client_, collection_backend_);
    current_albumcover_loader_ = make_shared<CurrentAlbumCoverLoader>(make_shared<AlbumCoverLoader>(tagger_client_));

    playlist_manager_ = std::make_unique<PlaylistManager>(task_manager_, tagger_client_, make_shared<UrlHandlers>(), playlist_backend_, collection_backend_, current_albumcover_loader_);
    playlist_manager_->Init(&sequence_, &playlist_container_);

  }

  void TearDown() override {
    playlist_manager_.reset();
    QCoreApplication::processEvents();
    database_->Close();
  }

  // Creates the playlist manager again, which restores the open playlists from the database like when starting.
  void RestartPlaylistManager() {
    playlist_manager_.reset();
    playlist_manager_ = std::make_unique<PlaylistManager>(task_manager_, tagger_client_, make_shared<UrlHandlers>(), playlist_backend_, collection_backend_, current_albumcover_loader_);
    playlist_manager_->Init(&sequence_, &playlist_container_);
  }

  static void WaitForRestoreFinished(Playlist *playlist, const int timeout_ms = 5000) {
    if (!playlist->is_restoring()) return;
    QEventLoop loop;
    QObject::connect(playlist, &Playlist::RestoreFinished, &loop, &QEventLoop::quit);
    bool timed_out = false;
    QTimer::singleShot(timeout_ms, &loop, [&loop, &timed_out]() {
      timed_out = true;
      loop.quit();
    });
    loop.exec();
    if (timed_out) {
      FAIL() << "Timed out after " << timeout_ms << " ms waiting for Playlist::RestoreFinished";
    }
  }

  // Waits for the open playlists to be restored, so saving the pending changes when exiting only waits for the playlists of the test.
  void WaitForOpenPlaylistsRestored() const {
    const QList<Playlist*> open_playlists = playlist_manager_->GetAllPlaylists();
    for (Playlist *open_playlist : open_playlists) {
      WaitForRestoreFinished(open_playlist);
    }
  }

  // Adds a favorite playlist which is still restoring, with an item added while restoring.
  int AddRestoringFavoritePlaylistWithItem() {
    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    Playlist *playlist = playlist_manager_->playlist(id);
    EXPECT_TRUE(playlist->is_restoring());
    playlist_manager_->Favorite(id, true);
    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    return id;
  }

  // Creates a local file outside the collection, which is loaded asynchronously when it's added to a playlist.
  QUrl CreateLocalFile(const QString &filename) const {
    const QString path = temp_dir_.filePath(filename);
    QFile file(path);
    EXPECT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("data");
    return QUrl::fromLocalFile(path);
  }

  static void DropUrl(Playlist *playlist, const QUrl &url, const bool clear_first) {
    MimeData mimedata(clear_first);
    mimedata.setUrls(QList<QUrl>() << url);
    playlist->dropMimeData(&mimedata, Qt::CopyAction, -1, 0, QModelIndex());
  }

  // Waits for the asynchronous loads to be done and for at least the given number of rows.
  void WaitForLoadedUrls(Playlist *playlist, const int rows) const {
    ASSERT_TRUE(QTest::qWaitFor([this, playlist, rows]() { return playlist->rowCount(QModelIndex()) >= rows && task_manager_->GetTasks().isEmpty(); }, 10000));
    QTest::qWait(200);
  }

  // Adds a stream, and emits the loaded metadata of the same stream from an inserter, with the load cancelled first if requested, returning the resulting title.
  QString TitleAfterLoadFinished(const bool cancel) {
    WaitForOpenPlaylistsRestored();
    Playlist *playlist = playlist_manager_->current();
    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Stream"_s));
    SongLoaderInserter *inserter = new SongLoaderInserter(task_manager_, tagger_client_, make_shared<UrlHandlers>(), collection_backend_);
    inserter->Load(playlist, -1, false, false, false, QList<QUrl>());
    if (cancel) Q_EMIT playlist->PendingInsertsCancelled();
    Song loaded_song = playlist->item_at(0)->EffectiveMetadata();
    loaded_song.set_title(u"Loaded"_s);
    Q_EMIT inserter->EffectiveLoadFinished(SongList() << loaded_song);
    return playlist->item_at(0)->EffectiveMetadata().title();
  }

  static PlaylistItemPtr MakeStreamItem(const QString &title) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"http://example.com/"_s + title));
    return PlaylistItem::NewFromSong(song);
  }

  SongList AddCollectionSongsForMetadataRefresh() {

    collection_backend_->AddDirectory(temp_dir_.path());
    const CollectionDirectoryList directories = collection_backend_->GetAllDirectories();
    if (directories.isEmpty()) return SongList();
    SongList songs;
    for (int i = 0; i < 2; ++i) {
      Song song(Song::Source::Collection);
      song.Init(i == 0 ? u"Zulu"_s : u"Middle"_s, u"Original artist"_s, u"Album"_s, 180000000000LL);
      song.set_filetype(Song::FileType::FLAC);
      song.set_directory_id(directories.first().id);
      song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(QStringLiteral("metadata-%1.flac").arg(i))));
      song.set_track(i == 0 ? 9 : 5);
      songs << song;
    }
    collection_backend_->AddOrUpdateSongs(songs);
    for (Song &song : songs) song = collection_backend_->GetSongByUrl(song.url());
    return songs;

  }

  // Leave one copy in the worker's result, one in the playlist and one in the undo stack.
  void PrepareCollectionSongCopies(const Song &song) {
    const int id = playlist_manager_->current_id();
    playlist_manager_->current()->InsertSongsOrCollectionItems({song});
    playlist_manager_->current()->SavePending();
    ASSERT_EQ(1, WaitForSavedItems(id).size());
    RestartPlaylistManager();
    ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
    Playlist *playlist = playlist_manager_->current();
    ASSERT_EQ(id, playlist->id());
    ASSERT_TRUE(playlist->is_restoring());
    ASSERT_EQ(0, playlist->rowCount());
    playlist->InsertSongsOrCollectionItems({song, song});
    playlist->undo_stack()->clear();
    ASSERT_TRUE(playlist->removeRows(1, 1));
  }

  void CheckCollectionSongCopies(const Song &expected) {
    Playlist *playlist = playlist_manager_->current();
    ASSERT_TRUE(playlist->is_restoring());
    ASSERT_TRUE(playlist->undo_stack()->canUndo());
    playlist->undo_stack()->undo();
    ASSERT_EQ(2, playlist->rowCount());
    WaitForRestoreFinished(playlist);
    ASSERT_EQ(3, playlist->rowCount());
    for (int row = 0; row < playlist->rowCount(); ++row) {
      SCOPED_TRACE(row);
      const Song stored = playlist->item_at(row)->OriginalMetadata();
      EXPECT_EQ(expected.id(), stored.id());
      EXPECT_EQ(expected.directory_id(), stored.directory_id());
      EXPECT_EQ(expected.url(), stored.url());
      EXPECT_EQ(expected.title(), stored.title());
    }
  }

  // Adds a second playlist, so it can be closed, and adds an item to it, which only starts the save timer.
  int AddPlaylistWithPendingItem(const bool favorite) {

    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    Playlist *playlist = playlist_manager_->playlist(id);
    WaitForRestoreFinished(playlist);
    if (favorite) playlist_manager_->Favorite(id, true);
    // Let the save of the new playlist, if any, finish, so only the added item is pending.
    playlist->SavePending();
    QCoreApplication::processEvents();

    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    return id;

  }

  // Processes events until the playlist has items in the database, or the timeout.
  PlaylistItemPtrList WaitForSavedItems(const int id, const int timeout_ms = 5000) const {
    QElapsedTimer timer;
    timer.start();
    PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(id);
    while (items.isEmpty() && timer.elapsed() < timeout_ms) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
      items = playlist_backend_->GetPlaylistItems(id);
    }
    return items;
  }

  bool ExecSql(const QString &sql) const {
    QMutexLocker l(database_->Mutex());
    QSqlDatabase db(database_->Connect());
    QSqlQuery query(db);
    return query.exec(sql);
  }

  void SetPlaylistItemsReadable(const bool readable) const {
    ASSERT_TRUE(ExecSql(readable ? u"ALTER TABLE hidden_playlist_items RENAME TO playlist_items"_s : u"ALTER TABLE playlist_items RENAME TO hidden_playlist_items"_s));
  }

  // Restarts with the playlists failing to restore.
  void RestartWithFailedRestore() {
    ASSERT_NO_FATAL_FAILURE(SetPlaylistItemsReadable(false));
    RestartPlaylistManager();
    ASSERT_TRUE(QTest::qWaitFor([this]() {
      const QList<Playlist*> open_playlists = playlist_manager_->GetAllPlaylists();
      return std::none_of(open_playlists.begin(), open_playlists.end(), [](const Playlist *open_playlist) { return open_playlist->is_restoring(); });
    }, 5000));
  }

  // Adds a favorite playlist with a saved item, which failed to restore, the items can't be read until SetPlaylistItemsReadable() is called.
  void AddPlaylistWithFailedRestore(int &id) {
    WaitForOpenPlaylistsRestored();
    playlist_manager_->New(u"Second"_s);
    id = playlist_manager_->current_id();
    WaitForOpenPlaylistsRestored();
    playlist_manager_->Favorite(id, true);
    playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Saved"_s));
    playlist_manager_->current()->SavePending();
    ASSERT_EQ(1, WaitForSavedItems(id).count());
    ASSERT_NO_FATAL_FAILURE(RestartWithFailedRestore());
    ASSERT_NE(nullptr, playlist_manager_->playlist(id));
    ASSERT_EQ(0, playlist_manager_->playlist(id)->rowCount());
  }

  void CreateCuePlaylist(int &id) {

    const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
    QFile sheet(cue_path);
    ASSERT_TRUE(sheet.open(QIODevice::WriteOnly));
    sheet.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
    sheet.close();
    const QString audio_path = temp_dir_.filePath(u"album.flac"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, audio_path));
    Song song(Song::Source::LocalFile);
    song.Init(u"Saved title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(audio_path));
    song.set_cue_path(cue_path);
    song.set_filetype(Song::FileType::FLAC);
    song.set_valid(true);
    id = playlist_backend_->CreatePlaylist(u"CUE"_s, QString());
    ASSERT_NE(-1, id);
    playlist_backend_->SavePlaylist(id, {PlaylistItem::NewFromSong(song)->CreateSaveData()}, -1, nullptr);

  }

  void CheckRetryOnCloseOrExit(bool in_flight);

  QStringList SavedTitles(const int id) const {
    QStringList titles;
    const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(id);
    for (const PlaylistItemPtr &item : items) {
      titles << item->OriginalMetadata().title();
    }
    return titles;
  }

  QTemporaryDir temp_dir_;
  SharedPtr<TaggerClient> tagger_client_;
  QThread *tagger_client_thread_;
  PlaylistSequence sequence_;
  PlaylistContainer playlist_container_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> collection_backend_;
  SharedPtr<PlaylistBackend> playlist_backend_;
  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader_;
  std::unique_ptr<PlaylistManager> playlist_manager_;
};

// Occupy just the file workers, like CUE sheets on an unreachable share.
class BlockedCueReads {
 public:
  BlockedCueReads() {
    const auto started = make_shared<QSemaphore>();
    for (int i = 0; i < count_; ++i) {
      pool_->start([started, gate = gate_]() {
        started->release();
        gate->acquire();
      });
    }
    EXPECT_TRUE(started->tryAcquire(count_, 5000));
  }

  ~BlockedCueReads() { Release(); }

  void Release() {
    if (!gate_) return;
    gate_->release(count_);
    gate_.reset();
    EXPECT_TRUE(pool_->waitForDone(5000));
  }

 private:
  Q_DISABLE_COPY_MOVE(BlockedCueReads)
  QThreadPool *pool_ = PlaylistBackend::FileThreadPool();
  const int count_ = pool_->maxThreadCount();
  SharedPtr<QSemaphore> gate_ = make_shared<QSemaphore>();
};

TEST_F(PlaylistManagerTest, ClearDoesNotWaitForCueSheetsOrBlockOtherRestores) {

  WaitForOpenPlaylistsRestored();
  int id = -1;
  ASSERT_NO_FATAL_FAILURE(CreateCuePlaylist(id));
  BlockedCueReads reads;
  playlist_manager_->Open(id);
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);

  const int other_id = playlist_backend_->CreatePlaylist(u"Stream"_s, QString());
  playlist_backend_->SavePlaylist(other_id, {MakeStreamItem(u"Other"_s)->CreateSaveData()}, -1, nullptr);
  playlist_manager_->Open(other_id);
  Playlist *other = playlist_manager_->playlist(other_id);
  ASSERT_NE(nullptr, other);
  WaitForRestoreFinished(other);
  ASSERT_EQ(1, other->rowCount());
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
  QCoreApplication::processEvents();
  ASSERT_TRUE(playlist->is_restoring());

  QSignalSpy done(playlist, &Playlist::RestoreDone);
  playlist->Clear();
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->is_restoring(); }, 5000));
  EXPECT_EQ(1, done.size());
  reads.Release();
  QCoreApplication::processEvents();
  EXPECT_EQ(0, playlist->rowCount());
  EXPECT_EQ(1, done.size());

}

TEST_F(PlaylistManagerTest, ExitWaitsForCueExportWithoutBlockingDatabase) {

  WaitForOpenPlaylistsRestored();
  int id = -1;
  ASSERT_NO_FATAL_FAILURE(CreateCuePlaylist(id));
  BlockedCueReads reads;
  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  QSignalSpy saved(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();

  // This notification must be delivered even though the file is still queued.
  QSignalSpy database_ready(&*playlist_backend_, &PlaylistBackend::PlaylistSaved);
  playlist_backend_->NotifyPlaylistSavedAsync(id, 1);
  ASSERT_TRUE(database_ready.wait(5000));
  EXPECT_TRUE(saved.isEmpty());
  EXPECT_FALSE(QFile::exists(filename));
  reads.Release();
  ASSERT_TRUE(QTest::qWaitFor([&saved]() { return saved.size() == 1; }, 5000));
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QByteArray data = file.readAll();
  EXPECT_TRUE(data.contains("CUE title"));
  EXPECT_FALSE(data.contains("Saved title"));

}

enum class ExportPath { Same, LinkedDirectory, DifferentCase, SeparateDirectory };

class PlaylistExportPathTest : public PlaylistManagerTest, public ::testing::WithParamInterface<ExportPath> {};

TEST_P(PlaylistExportPathTest, ExitSkipsSupersededCueExport) {

  WaitForOpenPlaylistsRestored();
  int id = -1;
  ASSERT_NO_FATAL_FAILURE(CreateCuePlaylist(id));
  QFile output(temp_dir_.filePath(u"saved.m3u"_s));
  QString latest = output.fileName();
  QTemporaryDir aliases;
  ASSERT_TRUE(aliases.isValid());
  if (GetParam() == ExportPath::LinkedDirectory) {
#ifdef Q_OS_UNIX
    const QString link = aliases.filePath(u"linked"_s);
    ASSERT_TRUE(QFile::link(temp_dir_.path(), link));
    latest = QDir(link).filePath(u"saved.m3u"_s);
#else
    GTEST_SKIP() << "QFile::link does not create directory symlinks here";
#endif
  }
  else if (GetParam() == ExportPath::DifferentCase) {
    latest = temp_dir_.filePath(u"SAVED.m3u"_s);
  }
  else if (GetParam() == ExportPath::SeparateDirectory) {
    latest = aliases.filePath(u"saved.m3u"_s);
  }
  BlockedCueReads reads;
  playlist_manager_->Save(id, u"Original"_s, output.fileName(), PlaylistSettings::PathType::Absolute);
  QSignalSpy database_ready(&*playlist_backend_, &PlaylistBackend::PlaylistSaved);
  playlist_backend_->NotifyPlaylistSavedAsync(id, 1);
  ASSERT_TRUE(database_ready.wait(5000));
  ASSERT_FALSE(output.exists());

  Playlist *current = playlist_manager_->current();
  current->InsertItems({MakeStreamItem(u"Latest"_s)});
  playlist_manager_->Save(current->id(), u"New"_s, latest, PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(QFile::exists(latest));
  // On a case-sensitive filesystem both exports are independent.
  const bool same_destination = output.exists();
  if (GetParam() != ExportPath::DifferentCase) {
    ASSERT_EQ(GetParam() != ExportPath::SeparateDirectory, same_destination);
  }
  QSignalSpy saved(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  if (!same_destination) reads.Release();
  EXPECT_TRUE(QTest::qWaitFor([&saved]() { return !saved.isEmpty(); }, 5000));
  reads.Release();
  QCoreApplication::processEvents();
  EXPECT_EQ(1, saved.size());
  QFile result(latest);
  ASSERT_TRUE(result.open(QIODevice::ReadOnly));
  EXPECT_TRUE(result.readAll().contains("http://example.com/Latest"));
  if (!same_destination) {
    EXPECT_TRUE(output.exists());
  }

}

INSTANTIATE_TEST_SUITE_P(Shutdown, PlaylistExportPathTest, ::testing::Values(ExportPath::Same, ExportPath::LinkedDirectory, ExportPath::DifferentCase, ExportPath::SeparateDirectory));

class PlaylistCueExitTest : public PlaylistManagerTest, public ::testing::WithParamInterface<std::tuple<bool, bool>> {};

TEST_P(PlaylistCueExitTest, WaitsOnlyForEditedRestoresAndPreservesLateEdits) {

  const auto [started, changed] = GetParam();
  WaitForOpenPlaylistsRestored();
  int id = -1;
  ASSERT_NO_FATAL_FAILURE(CreateCuePlaylist(id));
  BlockedCueReads reads;
  playlist_manager_->Open(id);
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  if (started) {
    ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(playlist->is_restoring());
  if (changed) playlist->InsertItems({MakeStreamItem(u"Added"_s)});

  QSignalSpy saved(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  if (changed) {
    ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
    QCoreApplication::processEvents();
    EXPECT_TRUE(saved.isEmpty());
  }
  else {
    ASSERT_TRUE(QTest::qWaitFor([&saved]() { return !saved.isEmpty(); }, 5000));
    EXPECT_TRUE(playlist->has_unrestored_items());
    EXPECT_EQ(0, playlist->rowCount());
    EXPECT_EQ(u"Saved title"_s, playlist_backend_->ReadPlaylistItems(id).first()->EffectiveMetadata().title());
  }
  reads.Release();
  ASSERT_TRUE(QTest::qWaitFor([&saved]() { return !saved.isEmpty(); }, 5000));
  EXPECT_EQ(1, saved.size());
  if (!changed) {
    // A final edit after skipping the CUE step must first recover the saved rows.
    playlist->InsertItems({MakeStreamItem(u"Added"_s)});
    playlist->SavePending();
    WaitForRestoreFinished(playlist);
    playlist->SavePending();
  }
  QCoreApplication::sendPostedEvents(&*playlist_backend_, QEvent::MetaCall);
  EXPECT_EQ(QStringList({u"CUE title"_s, u"Added"_s}), SavedTitles(id));

}

INSTANTIATE_TEST_SUITE_P(Shutdown, PlaylistCueExitTest, ::testing::Combine(::testing::Bool(), ::testing::Bool()));

class PlaylistCueRetryTest : public PlaylistManagerTest, public ::testing::WithParamInterface<bool> {};

TEST_P(PlaylistCueRetryTest, SkippedCueRestoreDoesNotConsumeRetryForLateEdit) {

  WaitForOpenPlaylistsRestored();
  int id = -1;
  ASSERT_NO_FATAL_FAILURE(CreateCuePlaylist(id));
  BlockedCueReads reads;
  playlist_manager_->Open(id);
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  if (GetParam()) {
    // Let the database result dispatch the CUE step before cancelling it.
    ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(playlist->is_restoring());

  // The unedited restore can be skipped, but an independent export still
  // keeps shutdown open long enough for an edit to arrive.
  playlist_manager_->Save(id, u"CUE"_s, temp_dir_.filePath(u"saved.m3u"_s), PlaylistSettings::PathType::Absolute);
  QSignalSpy saved(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->is_restoring(); }, 5000));
  ASSERT_TRUE(playlist->has_unrestored_items());
  ASSERT_TRUE(saved.isEmpty());

  playlist->InsertItems({MakeStreamItem(u"Late"_s)});
  ASSERT_NO_FATAL_FAILURE(SetPlaylistItemsReadable(false));
  QSignalSpy restored(playlist, &Playlist::RestoreDone);
  playlist->SavePending();
  // The first actual read for this edit fails. Make the rows readable
  // before delivering its result so the single retry can recover them.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
  ASSERT_NO_FATAL_FAILURE(SetPlaylistItemsReadable(true));
  reads.Release();
  ASSERT_TRUE(QTest::qWaitFor([&saved]() { return !saved.isEmpty(); }, 5000));
  QCoreApplication::sendPostedEvents(&*playlist_backend_, QEvent::MetaCall);
  EXPECT_EQ(2, restored.count());
  EXPECT_EQ(1, saved.count());
  EXPECT_EQ(QStringList({u"CUE title"_s, u"Late"_s}), SavedTitles(id));

}

INSTANTIATE_TEST_SUITE_P(Shutdown, PlaylistCueRetryTest, ::testing::Bool());

class PlaylistRatingTest : public PlaylistManagerTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(PlaylistManagerTest::SetUp());
    WaitForOpenPlaylistsRestored();
    const SongList songs = AddCollectionSongsForMetadataRefresh();
    ASSERT_EQ(2, songs.size());
    ASSERT_NE(-1, songs.first().id());
    url_ = songs.first().url();
    playlist_manager_->current()->InsertSongsOrCollectionItems({songs.first()});
    settings_.beginGroup(PlaylistSettings::kSettingsGroup);
  }

  void TearDown() override {
    PlaylistManagerTest::TearDown();
    Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));
  }

  float Rating() const { return collection_backend_->GetSongByUrl(url_).rating(); }

  void ClickRating(PlaylistView &view) {
    Playlist *playlist = playlist_manager_->current();
    view.SetItemDelegates();
    view.setModel(playlist->filter());
    view.SetPlaylist(playlist);
    view.setHeaderHidden(true);
    const int rating = static_cast<int>(Playlist::Column::Rating);
    for (int column = 0; column < view.header()->count(); ++column) {
      view.header()->setSectionHidden(column, column != rating);
    }
    view.resize(300, 300);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    const QModelIndex idx = view.model()->index(0, rating);
    ASSERT_TRUE(idx.data(Playlist::Role_CanSetRating).toBool());
    const QPoint pos = view.visualRect(idx).center();
    ASSERT_EQ(idx, view.indexAt(pos));
    QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);
    // A rating change is queued to the collection backend even in this thread.
    QCoreApplication::sendPostedEvents(&*collection_backend_, QEvent::MetaCall);
    EXPECT_TRUE(view.selectionModel()->isSelected(idx));
  }

  Settings settings_;
  QUrl url_;
};

// A checked lock in a restored header must also prevent writes to the collection.
TEST_F(PlaylistRatingTest, RatingLockIsRestored) {

  settings_.setValue(PlaylistSettings::kRatingLocked, true);
  const float original = Rating();
  {
    PlaylistView view;
    ASSERT_NO_FATAL_FAILURE(ClickRating(view));
    EXPECT_FLOAT_EQ(original, Rating());
    view.SaveSettings();
    EXPECT_TRUE(settings_.value(PlaylistSettings::kRatingLocked).toBool());

    QAction *lock = nullptr;
    const QList<QAction*> actions = view.header()->findChildren<QAction*>();
    for (QAction *action : actions) {
      if (action->text() == PlaylistHeader::tr("&Lock rating")) lock = action;
    }
    ASSERT_NE(nullptr, lock);
    ASSERT_TRUE(lock->isChecked());
    lock->trigger();
    view.SaveSettings();
    EXPECT_FALSE(settings_.value(PlaylistSettings::kRatingLocked).toBool());
  }
  PlaylistView reopened;
  ASSERT_NO_FATAL_FAILURE(ClickRating(reopened));
  EXPECT_GT(Rating(), 0.0F);
  EXPECT_NE(original, Rating());

}

TEST_F(PlaylistRatingTest, RatingCantBeChangedWithoutEditTriggers) {

  settings_.setValue(PlaylistSettings::kRatingLocked, false);
  const float original = Rating();
  {
    PlaylistView preview;
    preview.setEditTriggers(QAbstractItemView::NoEditTriggers);
    ASSERT_NO_FATAL_FAILURE(ClickRating(preview));
    EXPECT_FLOAT_EQ(original, Rating());
  }
  // Disabling inline text editing in a regular playlist still allows ratings.
  PlaylistView editable;
  editable.setEditTriggers(QAbstractItemView::EditKeyPressed);
  ASSERT_NO_FATAL_FAILURE(ClickRating(editable));
  EXPECT_GT(Rating(), 0.0F);

}

class PlaylistManagerCollectionRefreshTest : public PlaylistManagerTest, public ::testing::WithParamInterface<bool> {};

TEST_P(PlaylistManagerCollectionRefreshTest, RefreshedCollectionTagsSurviveStoppingDecoderMetadata) {

  WaitForOpenPlaylistsRestored();
  const SongList songs = AddCollectionSongsForMetadataRefresh();
  ASSERT_EQ(2, songs.count());
  ASSERT_NE(-1, songs.first().id());
  Playlist *playlist = playlist_manager_->current();
  if (GetParam()) playlist = playlist_manager_->ShowAlbum(songs, u"Album"_s);
  else playlist->InsertSongsOrCollectionItems(songs);
  playlist_manager_->SetActiveToCurrent();
  playlist->set_current_row(0);
  const PlaylistItemPtr item = playlist->current_item();
  ASSERT_TRUE(item);

  // The decoder can see edited tags before the scanner has refreshed the collection.
  Song scanned = songs.first();
  scanned.set_title(u"Alpha"_s);
  scanned.set_artist(u"Refreshed artist"_s);
  scanned.set_track(1);
  Song decoder = scanned;
  decoder.set_samplerate(96000);
  decoder.set_bitdepth(24);
  decoder.set_bitrate(2304);
  ASSERT_TRUE(playlist->UpdateItemMetadata(item, decoder, true));
  ASSERT_TRUE(item->HasStreamMetadata());
  ASSERT_EQ(u"Zulu"_s, item->OriginalMetadata().title());
  ASSERT_EQ(u"Alpha"_s, item->EffectiveMetadata().title());

  // Exercise the real backend signal, rather than updating the playlist directly.
  QSignalSpy changed(&*collection_backend_, &CollectionBackend::SongsChanged);
  collection_backend_->AddOrUpdateScannedSongs(SongList{scanned}, SongList{songs.first()});
  ASSERT_EQ(1, changed.count());
  EXPECT_EQ(u"Alpha"_s, collection_backend_->GetSongByUrl(scanned.url()).title());
  EXPECT_EQ(u"Alpha"_s, item->OriginalMetadata().title());
  EXPECT_EQ(u"Refreshed artist"_s, item->OriginalMetadata().artist());
  EXPECT_EQ(1, item->OriginalMetadata().track());
  EXPECT_EQ(96000, item->EffectiveMetadata().samplerate());
  EXPECT_EQ(24, item->EffectiveMetadata().bitdepth());
  EXPECT_EQ(2304, item->EffectiveMetadata().bitrate());

  // Player::Stop clears the current row, which removes temporary decoder metadata.
  playlist->set_current_row(-1);
  EXPECT_FALSE(item->HasStreamMetadata());
  EXPECT_EQ(u"Alpha"_s, item->EffectiveMetadata().title());
  EXPECT_EQ(u"Refreshed artist"_s, item->EffectiveMetadata().artist());
  EXPECT_EQ(1, item->EffectiveMetadata().track());
  EXPECT_EQ(u"Alpha"_s, playlist->index(0, static_cast<int>(Playlist::Column::Title)).data().toString());

}

INSTANTIATE_TEST_SUITE_P(RegularPlaylistAndAlbumPreview, PlaylistManagerCollectionRefreshTest, ::testing::Bool());

TEST_F(PlaylistManagerTest, SortingAfterCollectionRefreshAndStopUsesRefreshedTags) {

  WaitForOpenPlaylistsRestored();
  const SongList songs = AddCollectionSongsForMetadataRefresh();
  ASSERT_EQ(2, songs.count());
  ASSERT_NE(-1, songs.first().id());
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertSongsOrCollectionItems(songs);
  const PlaylistItemPtr changed_item = playlist->item_at(0);
  const PlaylistItemPtr other_item = playlist->item_at(1);
  playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_EQ(other_item, playlist->item_at(0));
  playlist->set_current_row(playlist->row_of(changed_item));
  Song scanned = songs.first();
  scanned.set_title(u"Alpha"_s);
  scanned.set_track(1);
  ASSERT_TRUE(playlist->UpdateItemMetadata(changed_item, scanned, true));
  collection_backend_->AddOrUpdateScannedSongs(SongList{scanned}, SongList{songs.first()});
  playlist->set_current_row(-1);

  // Sorting is explicit: the automatic-sort preference applies when inserting tracks.
  playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  EXPECT_EQ(changed_item, playlist->item_at(0));
  EXPECT_EQ(other_item, playlist->item_at(1));
  playlist->sort(static_cast<int>(Playlist::Column::Track), Qt::DescendingOrder);
  EXPECT_EQ(other_item, playlist->item_at(0));
  EXPECT_EQ(changed_item, playlist->item_at(1));
  playlist->sort(static_cast<int>(Playlist::Column::Track), Qt::AscendingOrder);
  EXPECT_EQ(changed_item, playlist->item_at(0));
  EXPECT_EQ(other_item, playlist->item_at(1));

}

TEST_F(PlaylistManagerTest, RemovedCollectionSongsAreUpdated) {

  WaitForOpenPlaylistsRestored();
  const SongList songs = AddCollectionSongsForMetadataRefresh();
  ASSERT_EQ(2, songs.count());
  Playlist *playlist = playlist_manager_->current();
  Song other_directory = songs.first();
  other_directory.set_directory_id(other_directory.directory_id() + 1);
  playlist->InsertSongsOrCollectionItems({songs.first(), other_directory});
  // Make the remove command the only reference in the undo history.
  playlist->undo_stack()->clear();
  Song decoder = songs.first();
  decoder.set_samplerate(96000);
  ASSERT_TRUE(playlist->UpdateItemMetadata(playlist->item_at(0), decoder, true));
  ASSERT_TRUE(playlist->removeRows(0, 2));

  // Refresh the same song while it is visible in Album Mode.
  Playlist *preview = playlist_manager_->ShowAlbum(songs, u"Album"_s);
  Song changed = songs.first();
  changed.set_title(u"Alpha"_s);
  collection_backend_->AddOrUpdateScannedSongs({changed}, {songs.first()});
  EXPECT_EQ(changed.title(), preview->item_at(0)->OriginalMetadata().title());

  playlist->undo_stack()->undo();
  ASSERT_EQ(2, playlist->rowCount());
  EXPECT_EQ(changed.title(), playlist->item_at(0)->OriginalMetadata().title());
  EXPECT_EQ(changed.title(), playlist->item_at(0)->EffectiveMetadata().title());
  EXPECT_EQ(96000, playlist->item_at(0)->EffectiveMetadata().samplerate());
  EXPECT_EQ(other_directory.title(), playlist->item_at(1)->OriginalMetadata().title());

}

TEST_F(PlaylistManagerTest, RedoneCollectionInsertsUseUpdatedTags) {

  WaitForOpenPlaylistsRestored();
  SongList songs = AddCollectionSongsForMetadataRefresh();
  ASSERT_EQ(2, songs.count());
  Playlist *playlist = playlist_manager_->current();
  playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  // With automatic sorting the insert is a child of a macro.
  for (const bool auto_sort : {false, true}) {
    SCOPED_TRACE(auto_sort);
    playlist->set_auto_sort(auto_sort);
    playlist->InsertSongsOrCollectionItems(songs);
    playlist->undo_stack()->undo();
    ASSERT_EQ(0, playlist->rowCount());
    songs.first().set_title(auto_sort ? u"Alpha"_s : u"Zulu 2"_s);
    collection_backend_->AddOrUpdateSongs({songs.first()});
    playlist->undo_stack()->redo();
    ASSERT_EQ(2, playlist->rowCount());
    EXPECT_EQ(songs.first().title(), playlist->item_at(0)->OriginalMetadata().title());
    EXPECT_EQ(songs.last().title(), playlist->item_at(1)->OriginalMetadata().title());
    // A later removal uses row numbers in the refreshed order, even after another undo/redo cycle.
    ASSERT_TRUE(playlist->removeRows(0, 1));
    playlist->undo_stack()->undo();
    playlist->undo_stack()->undo();
    ASSERT_EQ(0, playlist->rowCount());
    playlist->undo_stack()->redo();
    playlist->undo_stack()->redo();
    ASSERT_EQ(1, playlist->rowCount());
    EXPECT_EQ(songs.last().title(), playlist->item_at(0)->OriginalMetadata().title());
    playlist->Clear();
  }

}

TEST_F(PlaylistManagerTest, SongsChangedWhileRestoringAreUpdated) {

  WaitForOpenPlaylistsRestored();
  const SongList songs = AddCollectionSongsForMetadataRefresh();
  ASSERT_EQ(2, songs.count());
  const int id = playlist_manager_->current_id();
  playlist_manager_->current()->InsertSongsOrCollectionItems(songs);
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(2, WaitForSavedItems(id).count());

  RestartPlaylistManager();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);

  // Wait for the database read but leave the event that inserts the songs pending.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  ASSERT_TRUE(playlist->is_restoring());
  ASSERT_EQ(0, playlist->rowCount());
  Song changed = songs.first();
  for (const QString &title : {u"Changed"_s, u"Changed again"_s}) {
    changed.set_title(title);
    collection_backend_->AddOrUpdateSongs({changed});
  }
  ASSERT_TRUE(playlist->is_restoring());

  WaitForRestoreFinished(playlist);
  ASSERT_EQ(2, playlist->rowCount());
  EXPECT_EQ(changed.title(), playlist->item_at(0)->OriginalMetadata().title());
  EXPECT_EQ(songs.last().title(), playlist->item_at(1)->OriginalMetadata().title());

  changed.set_title(u"Changed later"_s);
  collection_backend_->AddOrUpdateSongs({changed});
  EXPECT_EQ(changed.title(), playlist->item_at(0)->OriginalMetadata().title());

}

TEST_F(PlaylistManagerTest, ReusedCollectionIdDoesNotReplaceLiveRemovedOrRestoringItems) {

  WaitForOpenPlaylistsRestored();
  const SongList songs = AddCollectionSongsForMetadataRefresh();
  ASSERT_EQ(2, songs.size());
  const Song original = songs.constLast();
  ASSERT_NO_FATAL_FAILURE(PrepareCollectionSongCopies(original));

  // The backend must protect the old ID even if a playlist has not been saved yet.
  collection_backend_->DeleteSongs({original});
  Song replacement = original;
  replacement.set_id(-1);
  replacement.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"replacement.flac"_s)));
  collection_backend_->AddOrUpdateSongs({replacement});
  replacement = collection_backend_->GetSongByUrl(replacement.url());
  ASSERT_GT(replacement.id(), original.id());
  // Also simulate a stale notification from an older database that reused the ID.
  replacement.set_id(original.id());
  replacement.set_title(u"Another file"_s);
  Q_EMIT collection_backend_->SongsChanged({replacement});

  CheckCollectionSongCopies(original);

}

TEST_F(PlaylistManagerTest, LiveRemovedAndRestoringItemsFollowMovesAndLaterEdits) {

  WaitForOpenPlaylistsRestored();
  const SongList songs = AddCollectionSongsForMetadataRefresh();
  ASSERT_EQ(2, songs.size());
  const Song original = songs.constFirst();
  QTemporaryDir destination;
  ASSERT_TRUE(destination.isValid());
  collection_backend_->AddDirectory(destination.path());
  const CollectionDirectoryList dirs = collection_backend_->GetAllDirectories();
  ASSERT_EQ(2, dirs.size());
  const int destination_id = dirs.constFirst().id == original.directory_id() ? dirs.constLast().id : dirs.constFirst().id;
  ASSERT_NO_FATAL_FAILURE(PrepareCollectionSongCopies(original));

  collection_backend_->SongPathChanged(original, QFileInfo(destination.filePath(u"moved.flac"_s)), destination_id);
  Song moved = collection_backend_->GetSongById(original.id());
  ASSERT_EQ(destination_id, moved.directory_id());
  const QString renamed = destination.filePath(u"renamed.flac"_s);
  collection_backend_->SongPathChanged(moved, QFileInfo(renamed), destination_id);
  moved = collection_backend_->GetSongById(original.id());
  ASSERT_EQ(QUrl::fromLocalFile(renamed), moved.url());
  moved.set_title(u"Edited after moving"_s);
  collection_backend_->AddOrUpdateSongs({moved});

  CheckCollectionSongCopies(moved);

}

TEST_F(PlaylistManagerTest, SummaryHasLengthOfSelectedSongsAfterRowsAreRemoved) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();
  PlaylistItemPtrList items;
  for (int i = 1; i <= 6; ++i) {
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s + QString::number(i), u"Artist"_s, u"Album"_s, i * 60 * kNsecPerSec);
    song.set_url(QUrl(u"test:track"_s + QString::number(i)));
    items << PlaylistItem::NewFromSong(song);
  }
  playlist->InsertItems(items);
  QSignalSpy summaries(playlist_manager_.get(), &PlaylistManager::SummaryTextChanged);
  PlaylistFilter *filter = playlist->filter();
  playlist_manager_->SelectionChanged(QItemSelection(filter->index(3, 0), filter->index(4, 0)));
  ASSERT_FALSE(summaries.isEmpty());
  const QString summary = summaries.takeLast().first().toString();
  ASSERT_TRUE(summary.startsWith(u"2 selected of 6 track"_s)) << summary.toStdString();
  const QString expected_summary = QString(summary).replace(u"of 6 track"_s, u"of 4 track"_s);

  // The selection moves up two rows in the filter, but its duration stays the same.
  ASSERT_TRUE(playlist->removeRows(0, 2));
  ASSERT_EQ(4, playlist->rowCount());
  ASSERT_FALSE(summaries.isEmpty());
  EXPECT_EQ(expected_summary, summaries.last().first().toString());

}

TEST_F(PlaylistManagerTest, ManualLocalRescanReportsProgressAndReadFailures) {

  WaitForOpenPlaylistsRestored();
  const QString filename = temp_dir_.filePath(u"rescan.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
  Song original(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &original).success());
  original.set_title(u"Original playlist title"_s);
  Song edited = original;
  edited.set_title(u"Edited on disk"_s);
  ASSERT_TRUE(tagger_client_->WriteFileBlocking(filename, edited).success());
  Song missing = original;
  const QString missing_filename = temp_dir_.filePath(u"missing.flac"_s);
  missing.set_url(QUrl::fromLocalFile(missing_filename));
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems({PlaylistItem::NewFromSong(original), PlaylistItem::NewFromSong(missing)});
  const PlaylistItemPtr item = playlist->item_at(0);
  QSignalSpy status(&*playlist_manager_, &PlaylistManager::StatusMessage);
  QSignalSpy errors(&*playlist_manager_, &PlaylistManager::Error);
  QList<quint64> progress;
  QObject progress_receiver;
  QObject::connect(&*task_manager_, &TaskManager::TasksChanged, &progress_receiver, [this, &progress]() {
    for (const TaskManager::Task &task : task_manager_->GetTasks()) {
      if (task.name == u"Rescanning local tracks"_s && task.progress_max == 2) progress << task.progress;
    }
  });

  // Duplicate row numbers from a multi-column selection count only once.
  playlist->RescanItems({0, 1, 0, -1, 999});
  ASSERT_EQ(1, task_manager_->GetTasks().count());
  EXPECT_EQ(2, task_manager_->GetTasks().first().progress_max);
  EXPECT_EQ(0, task_manager_->GetTasks().first().progress);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return task_manager_->GetTasks().isEmpty(); }, 5000));
  ASSERT_EQ(2, status.count());
  EXPECT_TRUE(status.last().first().toString().contains(u"1 scanned, 1 failed, 0 cancelled"_s));
  EXPECT_TRUE(progress.contains(1));
  EXPECT_TRUE(progress.contains(2));
  ASSERT_EQ(1, errors.count());
  EXPECT_TRUE(errors.first().first().toString().contains(missing_filename));
  EXPECT_EQ(u"Edited on disk"_s, item->OriginalMetadata().title());
  EXPECT_EQ(u"Edited on disk"_s, item->EffectiveMetadata().title());

}

TEST_F(PlaylistManagerTest, ReloadAndManualRescanKeepCueMetadata) {

  WaitForOpenPlaylistsRestored();
  const QString filename = temp_dir_.filePath(u"album.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  Song file(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &file).success());
  Song track(Song::Source::LocalFile);
  track.Init(u"Track title"_s, u"Track artist"_s, u"Album"_s, 100'000'000LL, 200'000'000LL);
  track.set_albumartist(u"CUE artist"_s);
  track.set_composer(u"CUE composer"_s);
  track.set_url(file.url());
  track.set_cue_path(temp_dir_.filePath(u"album.cue"_s));
  track.set_track(2);
  Playlist *playlist = playlist_manager_->current();
  Song stale = file;
  stale.set_title(u"Stale title"_s);
  playlist->InsertItems({PlaylistItem::NewFromSong(track), PlaylistItem::NewFromSong(stale)});
  const auto check_track = [playlist, &track]() {
    const Song saved = playlist->item_at(0)->OriginalMetadata();
    EXPECT_EQ(track.title(), saved.title());
    EXPECT_EQ(track.albumartist(), saved.albumartist());
    EXPECT_EQ(track.composer(), saved.composer());
    EXPECT_EQ(track.track(), saved.track());
    EXPECT_EQ(track.beginning_nanosec(), saved.beginning_nanosec());
    EXPECT_EQ(track.end_nanosec(), saved.end_nanosec());
    EXPECT_EQ(track.cue_path(), saved.cue_path());
  };

  playlist->ReloadItems({0, 1});
  ASSERT_TRUE(QTest::qWaitFor([playlist, &file]() { return playlist->item_at(1)->OriginalMetadata().title() == file.title(); }, 5000));
  check_track();

  // The manual rescan has its own asynchronous read path and progress counter.
  playlist->RescanItems({0, 1});
  ASSERT_EQ(1, task_manager_->GetTasks().count());
  EXPECT_EQ(1, task_manager_->GetTasks().first().progress_max);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return task_manager_->GetTasks().isEmpty(); }, 5000));
  check_track();

  QSignalSpy status(&*playlist_manager_, &PlaylistManager::StatusMessage);
  playlist->RescanItems({0});
  EXPECT_TRUE(task_manager_->GetTasks().isEmpty());
  ASSERT_EQ(1, status.count());
  EXPECT_TRUE(status.first().first().toString().contains(u"CUE"_s));

}

TEST_F(PlaylistManagerTest, ClosingPlaylistCancelsManualRescanAndFinishesItsTask) {

  WaitForOpenPlaylistsRestored();
  playlist_manager_->New(u"Rescan then close"_s);
  Playlist *playlist = playlist_manager_->current();
  WaitForRestoreFinished(playlist);
  Song missing(Song::Source::LocalFile);
  missing.Init(u"Unavailable"_s, u"Artist"_s, u"Album"_s, 123);
  missing.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"missing.flac"_s)));
  playlist->InsertItems({PlaylistItem::NewFromSong(missing)});
  QSignalSpy status(&*playlist_manager_, &PlaylistManager::StatusMessage);
  QSignalSpy errors(&*playlist_manager_, &PlaylistManager::Error);

  playlist->RescanItems({0});
  ASSERT_EQ(1, task_manager_->GetTasks().count());
  ASSERT_TRUE(playlist_manager_->Close(playlist->id()));
  EXPECT_TRUE(task_manager_->GetTasks().isEmpty());
  ASSERT_EQ(2, status.count());
  EXPECT_TRUE(status.last().first().toString().contains(u"cancelled: 0 scanned, 1 cancelled"_s));
  // A queued failed read cannot report completion after its playlist has closed.
  QCoreApplication::processEvents();
  EXPECT_EQ(2, status.count());
  EXPECT_EQ(0, errors.count());

}

TEST_F(PlaylistManagerTest, ManualLocalRescanReportsSuccessForAnUnchangedFile) {

  WaitForOpenPlaylistsRestored();
  const QString filename = temp_dir_.filePath(u"unchanged.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  Song original(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &original).success());
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems({PlaylistItem::NewFromSong(original)});
  QSignalSpy status(&*playlist_manager_, &PlaylistManager::StatusMessage);
  QSignalSpy errors(&*playlist_manager_, &PlaylistManager::Error);

  playlist->RescanItems({0});
  ASSERT_TRUE(QTest::qWaitFor([this]() { return task_manager_->GetTasks().isEmpty(); }, 5000));
  ASSERT_EQ(2, status.count());
  EXPECT_EQ(u"Local file rescan complete: 1 track(s) scanned."_s, status.last().first().toString());
  EXPECT_EQ(0, errors.count());
  EXPECT_EQ(original.title(), playlist->item_at(0)->OriginalMetadata().title());

}

TEST_F(PlaylistManagerTest, ManualLocalRescanCannotOverwriteANewerEdit) {

  WaitForOpenPlaylistsRestored();
  const QString filename = temp_dir_.filePath(u"superseded.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  Song original(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &original).success());
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems({PlaylistItem::NewFromSong(original)});
  const PlaylistItemPtr item = playlist->item_at(0);
  QSignalSpy status(&*playlist_manager_, &PlaylistManager::StatusMessage);

  playlist->RescanItems({0});
  // A later tag edit owns the row before the asynchronous rescan completes.
  item->BumpSaveGeneration();
  Song edited = original;
  edited.set_title(u"Newer edit"_s);
  playlist->UpdateItemMetadata(item, edited, false);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return task_manager_->GetTasks().isEmpty(); }, 5000));
  EXPECT_EQ(u"Newer edit"_s, item->OriginalMetadata().title());
  ASSERT_EQ(2, status.count());
  EXPECT_TRUE(status.last().first().toString().contains(u"cancelled: 0 scanned, 1 cancelled"_s));

}

TEST_F(PlaylistManagerTest, AlbumPreviewDoesNotCreateOrModifySavedPlaylists) {

  WaitForOpenPlaylistsRestored();
  Playlist *regular = playlist_manager_->current();
  const int regular_id = regular->id();
  regular->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Saved"_s));
  regular->SavePending();
  QCoreApplication::processEvents();
  const QList<int> ids = playlist_manager_->playlist_ids();
  const auto saved_playlists = playlist_backend_->GetAllPlaylists();
  QSignalSpy added(&*playlist_manager_, &PlaylistManager::PlaylistAdded);
  QSignalSpy closed(&*playlist_manager_, &PlaylistManager::PlaylistClosed);
  QSignalSpy active_changed(&*playlist_manager_, &PlaylistManager::ActiveChanged);

  const SongList songs{MakeStreamItem(u"Album track"_s)->EffectiveMetadata()};
  Playlist *preview = playlist_manager_->ShowAlbum(songs, u"Album"_s);
  ASSERT_TRUE(preview);
  EXPECT_TRUE(playlist_manager_->IsAlbumPlaylist(preview->id()));
  EXPECT_NE(-1, preview->id());
  EXPECT_EQ(preview, playlist_manager_->current());
  EXPECT_EQ(regular, playlist_manager_->active());
  EXPECT_EQ(regular_id, playlist_manager_->last_playlist_id());
  EXPECT_EQ(ids, playlist_manager_->playlist_ids());
  EXPECT_FALSE(preview->is_restoring());
  EXPECT_FALSE(preview->has_pending_save());

  // Playlist commands cannot turn a preview into saved user data or remove the last ordinary playlist.
  playlist_manager_->Rename(preview->id(), u"Renamed"_s);
  playlist_manager_->Favorite(preview->id(), true);
  EXPECT_FALSE(playlist_manager_->Close(preview->id()));
  EXPECT_FALSE(playlist_manager_->Close(regular_id));
  playlist_manager_->Delete(preview->id());
  playlist_manager_->ClearCurrent();
  playlist_manager_->InsertSongs(preview->id(), songs);
  playlist_manager_->RemoveItemsWithoutUndo(preview->id(), QList<int>{0});
  playlist_manager_->SavePendingPlaylistsAsync();
  QCoreApplication::processEvents();

  EXPECT_EQ(u"Album"_s, playlist_manager_->GetPlaylistName(preview->id()));
  EXPECT_FALSE(preview->is_favorite());
  EXPECT_EQ(songs, preview->GetAllSongs());
  EXPECT_EQ(0, added.count());
  EXPECT_EQ(0, closed.count());
  EXPECT_EQ(0, active_changed.count());
  ASSERT_EQ(saved_playlists.count(), playlist_backend_->GetAllPlaylists().count());
  EXPECT_EQ(u"Saved"_s, playlist_backend_->GetPlaylistItems(regular_id).first()->EffectiveMetadata().title());

  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  EXPECT_EQ(ids, playlist_manager_->playlist_ids());
  EXPECT_EQ(ids.count(), playlist_manager_->GetAllPlaylists().count());
  EXPECT_EQ(u"Saved"_s, playlist_manager_->playlist(regular_id)->GetAllSongs().first().title());

}

TEST_F(PlaylistManagerTest, AlbumBrowsingRetainsActiveSnapshotAndOnlyOnePreview) {

  WaitForOpenPlaylistsRestored();
  const int regular_id = playlist_manager_->current_id();
  const SongList album_a{MakeStreamItem(u"A1"_s)->EffectiveMetadata(), MakeStreamItem(u"A2"_s)->EffectiveMetadata()};
  const SongList album_b{MakeStreamItem(u"B1"_s)->EffectiveMetadata()};
  const SongList album_c{MakeStreamItem(u"C1"_s)->EffectiveMetadata()};
  QPointer<Playlist> playing = playlist_manager_->ShowAlbum(album_a, u"A"_s);
  playlist_manager_->SetActiveToCurrent();
  playing->set_current_row(0);
  const auto current_item = playing->current_item();
  QSignalSpy changed(&*playlist_manager_, &PlaylistManager::ActiveChanged);
  QSignalSpy rows_removed(playing, &Playlist::rowsRemoved);

  EXPECT_EQ(playing, playlist_manager_->ShowAlbum(album_a, u"A"_s));
  QPointer<Playlist> previous_preview = playlist_manager_->ShowAlbum(album_b, u"B"_s);
  EXPECT_NE(playing, previous_preview);
  EXPECT_EQ(3, playlist_manager_->GetAllPlaylists().count());
  Playlist *preview = playlist_manager_->ShowAlbum(album_c, u"C"_s);
  EXPECT_TRUE(previous_preview.isNull());
  EXPECT_EQ(3, playlist_manager_->GetAllPlaylists().count());
  ASSERT_TRUE(playing);
  EXPECT_EQ(playing, playlist_manager_->active());
  EXPECT_EQ(current_item, playing->current_item());
  EXPECT_EQ(album_a, playing->GetAllSongs());
  EXPECT_EQ(1, playing->next_row());
  EXPECT_EQ(0, rows_removed.count());
  EXPECT_EQ(0, changed.count());

  playlist_manager_->ShowPlaylists();
  EXPECT_EQ(regular_id, playlist_manager_->current_id());
  EXPECT_EQ(playing, playlist_manager_->active());
  EXPECT_EQ(preview, playlist_manager_->ShowAlbum(album_c, u"C"_s));
  playlist_manager_->SetActiveToCurrent();
  EXPECT_TRUE(playing.isNull());
  EXPECT_EQ(preview, playlist_manager_->active());
  EXPECT_EQ(2, playlist_manager_->GetAllPlaylists().count());

}

TEST_F(PlaylistManagerTest, ReturningFromAlbumRestoresRegularSelectionFilterAndScroll) {

  WaitForOpenPlaylistsRestored();
  auto manager = make_shared<PlaylistManager>(task_manager_, tagger_client_, make_shared<UrlHandlers>(), playlist_backend_, collection_backend_, current_albumcover_loader_);
  QPointer<QAction> undo;
  QPointer<QAction> redo;
  PlaylistContainer container;
  QObject::connect(&container, &PlaylistContainer::UndoRedoActionsChanged, &container, [&undo, &redo](QAction *undo_action, QAction *redo_action) {
    undo = undo_action;
    redo = redo_action;
  });
  container.SetManager(manager);
  manager->Init(&sequence_, &container);
  Playlist *regular = manager->current();
  WaitForRestoreFinished(regular);
  PlaylistItemPtrList items;
  for (int i = 0; i < 200; ++i) items << MakeStreamItem(QStringLiteral("Selected %1").arg(i));
  regular->InsertItems(items);
  EXPECT_TRUE(container.view()->structural_editing_enabled());
  regular->filter()->SetFilterString(u"Selected"_s);
  container.resize(800, 400);
  container.show();
  QCoreApplication::processEvents();
  const QItemSelection selection(regular->filter()->index(25, 0), regular->filter()->index(25, 0));
  container.view()->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
  QScrollBar *scroll = container.view()->verticalScrollBar();
  ASSERT_GT(scroll->maximum(), 137);
  scroll->setValue(137);
  manager->ShowAlbum(SongList{MakeStreamItem(u"Album"_s)->EffectiveMetadata()}, u"Album"_s);
  EXPECT_FALSE(container.view()->structural_editing_enabled());
  ASSERT_TRUE(undo);
  ASSERT_TRUE(redo);
  manager->current()->undo_stack()->push(new QUndoCommand(u"Metadata edit"_s));
  EXPECT_FALSE(undo->isEnabled());
  EXPECT_FALSE(redo->isEnabled());
  manager->current()->undo_stack()->undo();
  EXPECT_FALSE(undo->isEnabled());
  EXPECT_FALSE(redo->isEnabled());
  EXPECT_EQ(0, scroll->value());
  QSignalSpy current_changed(&*manager, &PlaylistManager::CurrentChanged);

  manager->ShowPlaylists();

  EXPECT_EQ(regular, manager->current());
  EXPECT_TRUE(container.view()->structural_editing_enabled());
  EXPECT_EQ(selection, manager->current_selection());
  EXPECT_EQ(selection, container.view()->selectionModel()->selection());
  EXPECT_EQ(u"Selected"_s, regular->filter()->filter_string());
  ASSERT_EQ(1, current_changed.count());
  EXPECT_EQ(137, current_changed.first().at(1).toInt());
  EXPECT_EQ(137, scroll->value());

}

TEST_F(PlaylistManagerTest, AlbumRefreshPreservesFilterSelectionQueueAndCurrentTrack) {

  WaitForOpenPlaylistsRestored();
  SongList songs{MakeStreamItem(u"First"_s)->EffectiveMetadata(), MakeStreamItem(u"Second"_s)->EffectiveMetadata()};
  Playlist *preview = playlist_manager_->ShowAlbum(songs, u"Album"_s);
  playlist_manager_->SetActiveToCurrent();
  preview->set_current_row(0);
  const auto current_item = preview->current_item();
  preview->filter()->SetFilterString(u"Second"_s);
  const QItemSelection selection(preview->filter()->index(0, 0), preview->filter()->index(0, 0));
  playlist_manager_->SelectionChanged(selection);
  preview->queue()->ToggleTracks(QModelIndexList{preview->index(1, 0)});
  QSignalSpy current_changed(&*playlist_manager_, &PlaylistManager::CurrentChanged);
  songs[0].set_playcount(songs[0].playcount() + 1);
  songs[0].set_title(u"Updated title"_s);

  EXPECT_EQ(preview, playlist_manager_->ShowAlbum(songs, u"Album"_s));
  EXPECT_EQ(0, current_changed.count());
  EXPECT_EQ(current_item, preview->current_item());
  EXPECT_EQ(u"Second"_s, preview->filter()->filter_string());
  EXPECT_EQ(selection, playlist_manager_->current_selection());
  EXPECT_EQ(1, preview->queue()->rowCount());

}

TEST_F(PlaylistManagerTest, ClosingLastShownRegularPlaylistWhileBrowsingChoosesRegularFallback) {

  WaitForOpenPlaylistsRestored();
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  WaitForOpenPlaylistsRestored();
  const int second_id = playlist_manager_->current_id();
  Playlist *preview = playlist_manager_->ShowAlbum(SongList(), u"Album"_s);
  EXPECT_TRUE(playlist_manager_->Close(second_id));
  EXPECT_EQ(preview, playlist_manager_->current());
  EXPECT_EQ(first_id, playlist_manager_->last_playlist_id());
  playlist_manager_->ShowPlaylists();
  EXPECT_EQ(first_id, playlist_manager_->current_id());

}

// Regression test: closing a favorite playlist within the save delay deleted the playlist with its save timer, so the last changes were lost.
TEST_F(PlaylistManagerTest, CloseFavoritePlaylistSavesPendingChanges) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

  ASSERT_TRUE(playlist_manager_->Close(id));
  // The save is queued to the playlist backend, long before the save timer would have fired.
  QCoreApplication::processEvents();

  EXPECT_EQ(id, playlist_backend_->GetPlaylist(id).id);
  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());

}

// Deleting a favorite playlist doesn't save its pending changes after the playlist is removed.
TEST_F(PlaylistManagerTest, DeleteFavoritePlaylistDoesNotSavePendingChanges) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;

  playlist_manager_->Delete(id);
  QCoreApplication::processEvents();

  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

}

// Closing a playlist which is not a favorite removes it, its pending changes are not saved.
TEST_F(PlaylistManagerTest, CloseOtherPlaylistDoesNotSavePendingChanges) {

  const int id = AddPlaylistWithPendingItem(false);
  if (HasFatalFailure()) return;

  ASSERT_TRUE(playlist_manager_->Close(id));
  QCoreApplication::processEvents();

  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

}

// Regression test: changes made while a favorite playlist is restored are only saved when it's restored, closing it before that deleted them.
TEST_F(PlaylistManagerTest, CloseFavoritePlaylistWhileRestoringSavesPendingChanges) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->playlist(id);
  // The restore started in the constructor only finishes from the event loop.
  ASSERT_TRUE(playlist->is_restoring());
  playlist_manager_->Favorite(id, true);
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));

  ASSERT_TRUE(playlist_manager_->Close(id));

  const PlaylistItemPtrList items = WaitForSavedItems(id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());
  EXPECT_EQ(id, playlist_backend_->GetPlaylist(id).id);

}

// Regression test: when a closed favorite playlist was removed from the favorites before its pending changes were saved, the save added its items again, for a playlist which doesn't exist.
TEST_F(PlaylistManagerTest, ClosedFavoritePlaylistRemovedBeforeSaveDoesNotSaveItems) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;

  // The save is queued to the playlist backend, the removal is not.
  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Favorite(id, false);
  QCoreApplication::processEvents();

  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

}

// Regression test: deleting a playlist which is not a favorite removed it twice, and emitted PlaylistDeleted() twice.
TEST_F(PlaylistManagerTest, DeletePlaylistEmitsPlaylistDeletedOnce) {

  for (const bool favorite : {false, true}) {
    SCOPED_TRACE(favorite);
    const int id = AddPlaylistWithPendingItem(favorite);
    if (HasFatalFailure()) return;

    QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PlaylistDeleted);
    playlist_manager_->Delete(id);
    QCoreApplication::processEvents();

    EXPECT_EQ(1, spy.count());
    EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
    EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());
  }

}

// Regression test: opening a closed favorite playlist before its pending changes were saved restored it from the database without them.
TEST_F(PlaylistManagerTest, ReopenClosedFavoritePlaylistBeforeSaveKeepsChanges) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);

  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Open(id);

  // The closed playlist is used again, and isn't deleted when its save is done.
  EXPECT_EQ(playlist.data(), playlist_manager_->playlist(id));
  QCoreApplication::processEvents();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  ASSERT_FALSE(playlist.isNull());
  EXPECT_EQ(1, playlist->rowCount(QModelIndex()));
  EXPECT_EQ(1, WaitForSavedItems(id).count());

}

// Regression test: opening a closed favorite playlist which was still restoring created another playlist, without the changes made while restoring.
TEST_F(PlaylistManagerTest, ReopenClosedFavoritePlaylistWhileRestoringKeepsChanges) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist->is_restoring());
  playlist_manager_->Favorite(id, true);
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));

  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Open(id);
  EXPECT_EQ(playlist.data(), playlist_manager_->playlist(id));

  WaitForRestoreFinished(playlist);
  ASSERT_FALSE(playlist.isNull());
  EXPECT_EQ(1, playlist->rowCount(QModelIndex()));
  const PlaylistItemPtrList items = WaitForSavedItems(id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());

}

// Regression test: when a closed favorite playlist was removed before its queued save ran, a new playlist could get the same id, and the save replaced its items.
TEST_F(PlaylistManagerTest, NewPlaylistAfterRemovingClosedFavoritePlaylistKeepsItsItems) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;

  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Favorite(id, false);
  playlist_manager_->New(u"Third"_s);
  const int new_id = playlist_manager_->current_id();
  QCoreApplication::processEvents();

  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());
  EXPECT_EQ(new_id, playlist_backend_->GetPlaylist(new_id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(new_id).isEmpty());

}

// Regression test: saving the pending changes when exiting didn't wait for a closed favorite playlist which was still restoring.
TEST_F(PlaylistManagerTest, SavePendingPlaylistsWaitsForClosedRestoringPlaylist) {

  // The open playlists are restored, so only the closed playlist is waited for.
  const QList<Playlist*> open_playlists = playlist_manager_->GetAllPlaylists();
  for (Playlist *open_playlist : open_playlists) {
    WaitForRestoreFinished(open_playlist);
  }

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist->is_restoring());
  playlist_manager_->Favorite(id, true);
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  ASSERT_TRUE(playlist_manager_->Close(id));

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_EQ(0, spy.count());

  ASSERT_TRUE(spy.wait(5000));
  // The save is queued before the playlist backend exits.
  QCoreApplication::processEvents();
  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());

}

// Regression test: closing a restoring favorite playlist after saving the pending changes when exiting started disconnected the exit handling, so it never finished.
TEST_F(PlaylistManagerTest, CloseRestoringFavoritePlaylistWhileExitingSavesIt) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_EQ(0, spy.count());
  ASSERT_TRUE(playlist_manager_->Close(id));

  ASSERT_TRUE(spy.wait(5000));
  QCoreApplication::processEvents();
  EXPECT_EQ(1, playlist_backend_->GetPlaylistItems(id).count());

}

TEST_F(PlaylistManagerTest, ChangesMadeWhileExitingAreSaved) {

  WaitForOpenPlaylistsRestored();
  Playlist *restored_playlist = playlist_manager_->current();
  const int restored_id = restored_playlist->id();
  const int restoring_id = AddRestoringFavoritePlaylistWithItem();

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  ASSERT_EQ(0, spy.count());

  // A restored playlist, and a new playlist which is restored after the one waited for.
  restored_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Restored"_s));
  ASSERT_TRUE(restored_playlist->has_pending_save());
  ASSERT_TRUE(playlist_manager_->New(u"New"_s));
  const int new_id = playlist_manager_->current_id();
  playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"New"_s));

  ASSERT_TRUE(spy.wait(5000));
  // The saves are queued before the playlist backend exits.
  QCoreApplication::processEvents();
  EXPECT_EQ(1, spy.count());
  EXPECT_EQ(QStringList() << u"Restored"_s, SavedTitles(restored_id));
  EXPECT_EQ(QStringList() << u"Added"_s, SavedTitles(restoring_id));
  EXPECT_EQ(QStringList() << u"New"_s, SavedTitles(new_id));

}

TEST_F(PlaylistManagerTest, DeletingPlaylistManagerWhileExitingDoesNotSavePlaylists) {

  WaitForOpenPlaylistsRestored();
  AddRestoringFavoritePlaylistWithItem();

  int saved_count = 0;
  QObject::connect(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved, &playlist_container_, [&saved_count]() { ++saved_count; });
  playlist_manager_->SavePendingPlaylistsAsync();
  playlist_manager_.reset();
  EXPECT_EQ(0, saved_count);

}

// Regression test: opening a closed restoring playlist again while exiting disconnected the exit handling, and it wasn't saved.
TEST_F(PlaylistManagerTest, ReopenClosedRestoringPlaylistWhileExitingSavesIt) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();
  ASSERT_TRUE(playlist_manager_->Close(id));

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  playlist_manager_->Open(id);

  ASSERT_TRUE(spy.wait(5000));
  QCoreApplication::processEvents();
  EXPECT_EQ(1, playlist_backend_->GetPlaylistItems(id).count());

}

// Regression test: removing a closed restoring playlist while exiting disconnected the exit handling, so it never finished.
TEST_F(PlaylistManagerTest, RemoveClosedRestoringPlaylistWhileExitingFinishes) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();
  // The pointer is taken before closing, playlist() only returns the open playlists.
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));
  ASSERT_FALSE(playlist.isNull());

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  playlist_manager_->Favorite(id, false);

  // The playlist is deleted right away, so its restore can't save it after it was removed.
  EXPECT_TRUE(playlist.isNull());
  EXPECT_EQ(1, spy.count());
  // The removal is queued before the exit is reported.
  QCoreApplication::processEvents();
  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

}

// Regression test: the view didn't disconnect RestoreFinished of the previous playlist, so a closed playlist being restored made the view jump to the last played song of the playlist shown.
TEST_F(PlaylistManagerTest, ViewIgnoresRestoreFinishedOfPreviousPlaylist) {

  WaitForOpenPlaylistsRestored();
  Playlist *first_playlist = playlist_manager_->current();
  first_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"First"_s) << MakeStreamItem(u"Second"_s));
  first_playlist->set_current_row(0);
  ASSERT_EQ(0, first_playlist->last_played_row());

  playlist_manager_->New(u"Second"_s);
  Playlist *second_playlist = playlist_manager_->current();
  ASSERT_NE(first_playlist, second_playlist);

  // Like PlaylistContainer::SetViewModel() does when the current playlist changes.
  PlaylistView *view = playlist_container_.view();
  view->setModel(second_playlist->filter());
  view->SetPlaylist(second_playlist);
  view->setModel(first_playlist->filter());
  view->SetPlaylist(first_playlist);

  // The user selects another song.
  const QModelIndex selected_index = first_playlist->filter()->mapFromSource(first_playlist->index(1, 0));
  view->setCurrentIndex(selected_index);

  Q_EMIT second_playlist->RestoreFinished();
  EXPECT_EQ(selected_index, view->currentIndex());

}

// Regression test: a closed playlist moved to another folder before it was saved kept the folder it was in when it was opened again.
TEST_F(PlaylistManagerTest, ReopenClosedPlaylistMovedToAnotherFolderUsesNewFolder) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));

  // Like PlaylistListContainer::PlaylistPathChanged() does for a closed playlist.
  playlist_backend_->SetPlaylistUiPath(id, u"Folder"_s);

  playlist_manager_->Open(id);
  ASSERT_EQ(playlist, playlist_manager_->playlist(id));
  EXPECT_EQ(u"Folder"_s, playlist->ui_path());

}

// Regression test: the closed playlists which were kept until they were saved were not updated when songs changed in the collection, so they had the old metadata when they were opened again.
TEST_F(PlaylistManagerTest, ReopenClosedPlaylistHasCollectionChanges) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();
  Playlist *playlist = playlist_manager_->playlist(id);

  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_id(1);
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile(u"/music/title.flac"_s));
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
  ASSERT_TRUE(playlist_manager_->Close(id));

  song.set_title(u"Changed title"_s);
  Q_EMIT collection_backend_->SongsChanged(SongList() << song);

  playlist_manager_->Open(id);
  ASSERT_EQ(playlist, playlist_manager_->playlist(id));
  const PlaylistItemPtrList items = playlist->collection_items(Song::Source::Collection, 1);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Changed title"_s, items.first()->EffectiveMetadata().title());

}

// Regression test: changes made after the save of a closed playlist was queued were lost, since the playlist was deleted when that save was done.
TEST_F(PlaylistManagerTest, ClosedPlaylistChangedAfterCloseIsSaved) {

  const int id = AddPlaylistWithPendingItem(true);
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));
  ASSERT_FALSE(playlist.isNull());

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));

  EXPECT_TRUE(QTest::qWaitFor([this, id]() { return playlist_backend_->GetPlaylistItems(id).count() == 2; }, 5000));
  EXPECT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));

}

// Regression test: changes made to a closed playlist after its save was queued were not saved when exiting.
TEST_F(PlaylistManagerTest, SavePendingPlaylistsSavesChangedClosedPlaylist) {

  WaitForOpenPlaylistsRestored();
  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));
  ASSERT_TRUE(playlist->has_pending_save());

  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_FALSE(playlist->has_pending_save());

}

// Regression test: songs could still be dragged from a closed favorite playlist, since it's kept until it's saved.
TEST_F(PlaylistManagerTest, DropAfterFavoritePlaylistClosedIsIgnoredUntilOpenedAgain) {

  WaitForOpenPlaylistsRestored();
  Playlist *destination_playlist = playlist_manager_->current();
  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  ScopedPtr<QMimeData> mimedata(playlist->mimeData(QModelIndexList() << playlist->index(0, 0)));
  ASSERT_TRUE(mimedata);

  ASSERT_TRUE(playlist_manager_->Close(id));
  destination_playlist->dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex());
  EXPECT_EQ(0, destination_playlist->rowCount(QModelIndex()));

  // The playlist is the same one when it's opened again, so the drag is valid again.
  playlist_manager_->Open(id);
  ASSERT_EQ(playlist, playlist_manager_->playlist(id));
  destination_playlist->dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex());
  EXPECT_EQ(1, destination_playlist->rowCount(QModelIndex()));

}

// Regression test: a closed playlist was deleted when a save was done, also when a newer save was queued behind it, so opening it again could read the old items from the database.
TEST_F(PlaylistManagerTest, ClosedPlaylistIsKeptUntilNewestSaveIsDone) {

  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));

  // The save timer fires before the notification of the first save is handled.
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));
  playlist->SavePending();
  ASSERT_FALSE(playlist->has_pending_save());

  // Opened right after the playlist manager handled the notification of the first save.
  Playlist *opened_playlist = nullptr;
  QObject::connect(&*playlist_backend_, &PlaylistBackend::PlaylistSaved, &*playlist_manager_, [this, id, &opened_playlist]() {
    playlist_manager_->Open(id);
    opened_playlist = playlist_manager_->playlist(id);
  }, Qt::SingleShotConnection);

  ASSERT_TRUE(QTest::qWaitFor([&opened_playlist]() { return opened_playlist != nullptr; }, 5000));
  EXPECT_EQ(playlist, opened_playlist);

}

// Regression test: the playlist created on the first run was not counted, so it was never reported that the playlists were loaded.
TEST_F(PlaylistManagerTest, AllPlaylistsLoadedIsSentOnFirstRun) {

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);
  ASSERT_EQ(1, playlist_manager_->GetAllPlaylists().count());
  EXPECT_EQ(0, spy.count());

  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(1, spy.count());

}

// Regression test: a playlist cleared while restoring never reported that it was loaded.
TEST_F(PlaylistManagerTest, AllPlaylistsLoadedIsSentWhenRestoringPlaylistIsCleared) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  RestartPlaylistManager();
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);

  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist->is_restoring());
  playlist->Clear();

  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(1, spy.count());

}

// Regression test: a playlist closed while restoring was deleted without reporting that it was loaded.
TEST_F(PlaylistManagerTest, AllPlaylistsLoadedIsSentWhenRestoringPlaylistIsClosed) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  RestartPlaylistManager();
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);

  ASSERT_TRUE(playlist_manager_->playlist(id)->is_restoring());
  ASSERT_TRUE(playlist_manager_->Close(id));

  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(1, spy.count());

}

// Regression test: a closed favorite playlist removed while restoring was deleted without reporting that it was loaded.
TEST_F(PlaylistManagerTest, AllPlaylistsLoadedIsSentWhenClosedRestoringPlaylistIsRemoved) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  playlist_manager_->Favorite(id, true);
  RestartPlaylistManager();
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);

  ASSERT_TRUE(playlist_manager_->playlist(id)->is_restoring());
  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Favorite(id, false);

  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(1, spy.count());

}

// Regression test: URLs still being loaded when the playlist was replaced were inserted together with the new items.
TEST_F(PlaylistManagerTest, ReplacingPlaylistCancelsUrlsBeingLoaded) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();
  const QUrl first_url = CreateLocalFile(u"first.mp3"_s);
  const QUrl second_url = CreateLocalFile(u"second.mp3"_s);

  DropUrl(playlist, first_url, true);
  DropUrl(playlist, second_url, true);

  WaitForLoadedUrls(playlist, 1);
  ASSERT_EQ(1, playlist->rowCount(QModelIndex()));
  EXPECT_EQ(second_url, playlist->item_at(0)->OriginalMetadata().url());

}

// Regression test: URLs still being loaded when the playlist was cleared were inserted in the cleared playlist.
TEST_F(PlaylistManagerTest, ClearingPlaylistCancelsUrlsBeingLoaded) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  DropUrl(playlist, CreateLocalFile(u"first.mp3"_s), false);
  playlist_manager_->ClearCurrent();

  // Wait for the loading thread to finish, the task is only added when it has started, then handle the signals it queued.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  QTest::qWait(200);
  EXPECT_EQ(0, playlist->rowCount(QModelIndex()));

  // URLs added after clearing are inserted.
  DropUrl(playlist, CreateLocalFile(u"second.mp3"_s), false);
  WaitForLoadedUrls(playlist, 1);
  EXPECT_EQ(1, playlist->rowCount(QModelIndex()));

}

// Regression test: the items of a smart playlist still being generated when the playlist was cleared were inserted in the cleared playlist.
TEST_F(PlaylistManagerTest, ClearingPlaylistCancelsSmartPlaylistBeingGenerated) {

  // Generates a stream item, without a collection.
  class StreamGenerator : public PlaylistGenerator {
   public:
    Type type() const override { return Type::Query; }
    void Load(const QByteArray &data) override { Q_UNUSED(data) }
    QByteArray Save() const override { return QByteArray(); }
    PlaylistItemPtrList Generate() override { return PlaylistItemPtrList() << MakeStreamItem(u"Generated"_s); }
  };

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  playlist->InsertSmartPlaylist(make_shared<StreamGenerator>());
  playlist_manager_->ClearCurrent();

  // Wait for the generating thread to finish, then handle the signals it queued.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  QTest::qWait(200);
  EXPECT_EQ(0, playlist->rowCount(QModelIndex()));

  // A smart playlist inserted after clearing is inserted.
  playlist->InsertSmartPlaylist(make_shared<StreamGenerator>());
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->rowCount(QModelIndex()) == 1; }, 10000));

}

// Adding URLs without replacing the playlist doesn't cancel the URLs being loaded.
TEST_F(PlaylistManagerTest, AppendingKeepsUrlsBeingLoaded) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  DropUrl(playlist, CreateLocalFile(u"first.mp3"_s), false);
  DropUrl(playlist, CreateLocalFile(u"second.mp3"_s), false);

  WaitForLoadedUrls(playlist, 2);
  EXPECT_EQ(2, playlist->rowCount(QModelIndex()));

}

// Regression test: the inserter was deleted with deleteLater() from the loading thread, so when deferred deletes were processed before its queued signals, it was deleted before the songs were inserted.
TEST_F(PlaylistManagerTest, LoadedUrlsAreInsertedWhenDeferredDeletesAreProcessedFirst) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  DropUrl(playlist, CreateLocalFile(u"song.mp3"_s), false);

  // Wait for the loading thread to finish, without handling the signals it queued, then process the deferred deletes before them, like QTest::qWaitFor() does.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

  WaitForLoadedUrls(playlist, 1);
  EXPECT_EQ(1, playlist->rowCount(QModelIndex()));

}

// Regression test: a cancelled load updated the items of the new load with the same URL.
TEST_F(PlaylistManagerTest, CancelledLoadDoesNotUpdateItems) {

  EXPECT_EQ(u"Stream"_s, TitleAfterLoadFinished(true));

}

// A load which isn't cancelled updates the items.
TEST_F(PlaylistManagerTest, LoadUpdatesItems) {

  EXPECT_EQ(u"Loaded"_s, TitleAfterLoadFinished(false));

}

// The queue of an open playlist is reported with the playlist, a closed playlist isn't used anymore.
TEST_F(PlaylistManagerTest, QueueChangedIsOnlySentForOpenPlaylists) {

  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::QueueChanged);

  Q_EMIT playlist->QueueChanged();
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(playlist, spy.first().at(0).value<Playlist*>());

  ASSERT_TRUE(playlist_manager_->Close(id));
  spy.clear();
  Q_EMIT playlist->QueueChanged();
  EXPECT_EQ(0, spy.count());

}

TEST_F(PlaylistManagerTest, NewPlaylistExportKeepsM3UEncodingAndNeverReplacesAnExistingFile) {

  WaitForOpenPlaylistsRestored();
  QTemporaryDir output;
  ASSERT_TRUE(output.isValid());
  const QString filename = output.filePath(u"First.m3u"_s);
  QSignalSpy errors(&*playlist_manager_, &PlaylistManager::Error);
  const auto save_new = [this, &filename](const QString &title) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/song"_s));
    playlist_manager_->parser()->Save(u"First"_s, {song}, filename, PlaylistSettings::PathType::Absolute, PlaylistParser::SaveMode::CreateNew);
  };

  // Staging under a name without the extension would change Latin-1 to UTF-8.
  save_new(u"Café"_s);
  ASSERT_TRUE(errors.isEmpty());
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QByteArray original = file.readAll();
  EXPECT_TRUE(original.contains(u"Café"_s.toLatin1()));
  file.close();

  // Two exports can both have checked the path when it was still free.
  save_new(u"Second writer"_s);
  ASSERT_EQ(1, errors.count());
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  EXPECT_EQ(original, file.readAll());
  EXPECT_EQ(QStringList{u"First.m3u"_s}, QDir(output.path()).entryList(QDir::Files | QDir::Hidden));

}

TEST_F(PlaylistManagerTest, SavingAllPlaylistsAsksBeforeReplacingFiles) {

  const auto remove_settings = qScopeGuard([]() { Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup)); });
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kLastSaveAllPath, temp_dir_.path());
    s.setValue(PlaylistSettings::kLastSaveAllExtension, u"m3u"_s);
    s.setValue(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::PathType::Absolute));
    s.endGroup();
  }

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/song"_s));
  playlist_manager_->New(u"First"_s, SongList() << song);
  playlist_manager_->New(u"Second"_s, SongList() << song);
  const int second_id = playlist_manager_->current_id();
  playlist_manager_->ShowAlbum({song}, u"Preview"_s);
  WaitForOpenPlaylistsRestored();

  const auto write_file = [this](const QString &filename) {
    QFile file(temp_dir_.filePath(filename));
    return file.open(QIODevice::WriteOnly) && file.write("old") == 3;
  };
  const auto read_file = [this](const QString &filename) {
    QFile file(temp_dir_.filePath(filename));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
  };

  // Accepts the dialog, and answers the question, if there is one.
  QMessageBox::StandardButton answer = QMessageBox::No;
  std::function<void()> change_during_confirmation;
  QStringList questions;
  QStringList details;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&answer, &questions, &details, &change_during_confirmation]() {
    QWidget *widget = QApplication::activeModalWidget();
    if (SavePlaylistsDialog *dialog = qobject_cast<SavePlaylistsDialog*>(widget)) {
      static_cast<QDialog*>(dialog)->accept();
    }
    else if (QMessageBox *message_box = qobject_cast<QMessageBox*>(widget)) {
      questions << message_box->text();
      details << message_box->detailedText();
      if (change_during_confirmation) change_during_confirmation();
      if (message_box->button(answer)) {
        EXPECT_EQ(message_box->button(QMessageBox::No), message_box->defaultButton());
        message_box->button(answer)->click();
      }
      else {
        message_box->reject();
      }
    }
  });
  timer.start(10);

  // Nothing is saved when the answer is no, also not the playlist without a file.
  ASSERT_TRUE(write_file(u"First.m3u"_s));
  playlist_manager_->SaveAllPlaylists();
  ASSERT_EQ(1, questions.count());
  EXPECT_TRUE(questions.constFirst().contains("First.m3u"_L1));
  EXPECT_EQ(u"old"_s, read_file(u"First.m3u"_s));
  EXPECT_FALSE(QFile::exists(temp_dir_.filePath(u"Second.m3u"_s)));

  // It only asks once for all the files.
  ASSERT_TRUE(write_file(u"Second.m3u"_s));
  questions.clear();
  details.clear();
  answer = QMessageBox::Yes;
  playlist_manager_->SaveAllPlaylists();
  ASSERT_EQ(1, questions.count());
  EXPECT_EQ(u"First.m3u\nSecond.m3u"_s, details.constFirst());
  EXPECT_TRUE(read_file(u"First.m3u"_s).contains("https://example.com/song"_L1));
  EXPECT_TRUE(read_file(u"Second.m3u"_s).contains("https://example.com/song"_L1));

  EXPECT_FALSE(QFile::exists(temp_dir_.filePath(u"Preview.m3u"_s)));

  // There is no question without existing files.
  const QStringList filenames = QDir(temp_dir_.path()).entryList(QStringList() << u"*.m3u"_s, QDir::Files);
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::remove(temp_dir_.filePath(filename)));
  }
  questions.clear();
  playlist_manager_->SaveAllPlaylists();
  EXPECT_TRUE(questions.isEmpty());
  EXPECT_TRUE(read_file(u"First.m3u"_s).contains("https://example.com/song"_L1));

  // Approval for Second must not overwrite a new First or export a closed tab.
  ASSERT_TRUE(QFile::remove(temp_dir_.filePath(u"First.m3u"_s)));
  ASSERT_TRUE(write_file(u"Second.m3u"_s));
  change_during_confirmation = [this, &write_file, second_id]() {
    EXPECT_TRUE(write_file(u"First.m3u"_s));
    EXPECT_TRUE(playlist_manager_->Close(second_id));
  };
  QSignalSpy errors(&*playlist_manager_, &PlaylistManager::Error);
  playlist_manager_->SaveAllPlaylists();
  ASSERT_EQ(1, questions.count());
  ASSERT_EQ(1, errors.count());
  EXPECT_TRUE(errors.constFirst().constFirst().toString().contains("First.m3u"_L1));
  EXPECT_EQ(u"old"_s, read_file(u"First.m3u"_s));
  EXPECT_EQ(u"old"_s, read_file(u"Second.m3u"_s));

#ifdef Q_OS_UNIX
  // A link that replaces a confirmed file must never redirect the export.
  ASSERT_TRUE(write_file(u"unrelated.txt"_s));
  errors.clear();
  questions.clear();
  change_during_confirmation = [this]() {
    const QString filename = temp_dir_.filePath(u"First.m3u"_s);
    EXPECT_TRUE(QFile::remove(filename));
    EXPECT_TRUE(QFile::link(temp_dir_.filePath(u"unrelated.txt"_s), filename));
  };
  playlist_manager_->SaveAllPlaylists();
  EXPECT_EQ(1, questions.count());
  EXPECT_EQ(1, errors.count());
  EXPECT_TRUE(QFileInfo(temp_dir_.filePath(u"First.m3u"_s)).isSymbolicLink());
  EXPECT_EQ(u"old"_s, read_file(u"unrelated.txt"_s));

  // On the next export the link is already present at preflight.
  change_during_confirmation = {};
  questions.clear();
  errors.clear();
  playlist_manager_->SaveAllPlaylists();
  EXPECT_TRUE(questions.isEmpty());
  EXPECT_EQ(1, errors.count());
  EXPECT_EQ(u"old"_s, read_file(u"unrelated.txt"_s));
#endif

}

TEST_F(PlaylistManagerTest, ExitWaitsForQueuedExportsAndLateEdits) {

  WaitForOpenPlaylistsRestored();
  Playlist *open = playlist_manager_->current();
  open->InsertItems({MakeStreamItem(u"Latest"_s)});
  const int id = playlist_backend_->CreatePlaylist(u"Closed"_s, QString());
  ASSERT_NE(-1, id);
  playlist_backend_->SavePlaylist(id, PlaylistItemSaveDataList() << MakeStreamItem(u"Saved"_s)->CreateSaveData(), -1, nullptr);

  // The first queued write is superseded. The independent copy must still finish.
  QFile latest(temp_dir_.filePath(u"latest.m3u"_s));
  QFile copy(temp_dir_.filePath(u"copy.m3u"_s));
  playlist_manager_->Save(id, u"Saved"_s, latest.fileName(), PlaylistSettings::PathType::Absolute);
  playlist_manager_->Save(id, u"Saved"_s, copy.fileName(), PlaylistSettings::PathType::Absolute);
  playlist_manager_->Save(open->id(), u"Latest"_s, latest.fileName(), PlaylistSettings::PathType::Absolute);

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved, &latest, [&latest, &copy]() {
    ASSERT_TRUE(latest.open(QIODevice::ReadOnly));
    EXPECT_TRUE(latest.readAll().contains("http://example.com/Latest"));
    ASSERT_TRUE(copy.open(QIODevice::ReadOnly));
    EXPECT_TRUE(copy.readAll().contains("http://example.com/Saved"));
  });
  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_EQ(0, spy.count());
  open->InsertItems({MakeStreamItem(u"Late"_s)});
  playlist_manager_->SavePendingPlaylistsAsync();
  ASSERT_TRUE(spy.wait(5000));
  QCoreApplication::processEvents();
  EXPECT_EQ(1, spy.count());
  EXPECT_EQ(QStringList({u"Latest"_s, u"Late"_s}), SavedTitles(open->id()));

}

TEST_F(PlaylistManagerTest, ExitRetriesAnInitialRestoreThatFailsWithPendingEdits) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  playlist_backend_->SavePlaylist(id, PlaylistItemSaveDataList() << MakeStreamItem(u"Saved"_s)->CreateSaveData(), -1, nullptr);
  ASSERT_NO_FATAL_FAILURE(SetPlaylistItemsReadable(false));
  RestartPlaylistManager();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(playlist->is_restoring());
  playlist->InsertItems({MakeStreamItem(u"Added"_s)});
  playlist->SavePending();

  QSignalSpy restores(playlist, &Playlist::RestoreDone);
  QObject::connect(playlist, &Playlist::RestoreDone, playlist, [this]() { SetPlaylistItemsReadable(true); }, Qt::SingleShotConnection);
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(2, restores.count());
  EXPECT_EQ(1, spy.count());
  // The backend save was queued before the exit signal, on this test's event loop.
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList({u"Saved"_s, u"Added"_s}), SavedTitles(id));

}

TEST_F(PlaylistManagerTest, ExitingFinishesWhenPlaylistBeingSavedToFileCannotBeRead) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_backend_->CreatePlaylist(u"Closed"_s, QString());
  ASSERT_NE(-1, id);
  playlist_backend_->SavePlaylist(id, PlaylistItemSaveDataList() << MakeStreamItem(u"Added"_s)->CreateSaveData(), -1, nullptr);

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));
  EXPECT_EQ(0, spy.count());

  SetPlaylistItemsReadable(false);
  const QString unread_filename = temp_dir_.filePath(u"unread.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, unread_filename, PlaylistSettings::PathType::Absolute);
  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_EQ(0, spy.count());
  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() > 0; }, 5000));
  EXPECT_EQ(1, spy.count());
  EXPECT_FALSE(QFile::exists(unread_filename));
  SetPlaylistItemsReadable(true);

}

TEST_F(PlaylistManagerTest, EarlierQueuedExportCannotOverwriteNewerSaveToSameFile) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  playlist_manager_->current()->InsertItems({MakeStreamItem(u"Original"_s)});
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(1, WaitForSavedItems(id).size());
  RestartPlaylistManager();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(playlist->is_restoring());

  // Keep a second destination to verify that independent snapshots still complete.
  QFile latest(temp_dir_.filePath(u"latest.m3u"_s));
  QFile copy(temp_dir_.filePath(u"copy.m3u"_s));
  playlist_manager_->Save(id, u"Original"_s, temp_dir_.path() + u"/./latest.m3u"_s, PlaylistSettings::PathType::Absolute);
  playlist_manager_->Save(id, u"Original"_s, copy.fileName(), PlaylistSettings::PathType::Absolute);

  // Clearing cancels the restore, so this save finishes before the queued reads.
  playlist->Clear();
  playlist->InsertItems({MakeStreamItem(u"New"_s)});
  playlist_manager_->Save(id, u"New"_s, latest.fileName(), PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(latest.exists());
  ASSERT_TRUE(QTest::qWaitFor([&copy, playlist]() { return copy.exists() && !playlist->is_restoring(); }, 5000));
  ASSERT_TRUE(copy.open(QIODevice::ReadOnly));
  EXPECT_TRUE(copy.readAll().contains("http://example.com/Original"));
  ASSERT_TRUE(latest.open(QIODevice::ReadOnly));
  const QByteArray data = latest.readAll();
  EXPECT_TRUE(data.contains("http://example.com/New"));
  EXPECT_FALSE(data.contains("http://example.com/Original"));

}

TEST_F(PlaylistManagerTest, ExportSkipsDeletedCollectionEntriesBeforeAndAfterRestore) {

  WaitForOpenPlaylistsRestored();
  const SongList songs = AddCollectionSongsForMetadataRefresh();
  ASSERT_EQ(2, songs.size());
  const int id = playlist_manager_->current_id();
  playlist_manager_->current()->InsertSongsOrCollectionItems(songs);
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(2, WaitForSavedItems(id).size());
  collection_backend_->DeleteSongs({songs.first()});
  collection_backend_->MarkSongsUnavailable({songs.last()});
  RestartPlaylistManager();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(playlist->is_restoring());

  // PLS counts every entry, including one with an empty URL.
  QFile restoring(temp_dir_.filePath(u"restoring.pls"_s));
  QFile restored(temp_dir_.filePath(u"restored.pls"_s));
  playlist_manager_->Save(id, u"Saved"_s, restoring.fileName(), PlaylistSettings::PathType::Absolute);
  WaitForRestoreFinished(playlist);
  playlist_manager_->Save(id, u"Saved"_s, restored.fileName(), PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(QTest::qWaitFor([&restoring]() { return restoring.exists(); }, 5000));
  ASSERT_TRUE(restoring.open(QIODevice::ReadOnly));
  ASSERT_TRUE(restored.open(QIODevice::ReadOnly));
  const QByteArray data = restored.readAll();
  EXPECT_EQ(restoring.readAll(), data);
  EXPECT_TRUE(data.contains("NumberOfEntries=1"));
  EXPECT_TRUE(data.contains("metadata-1.flac"));
  EXPECT_FALSE(data.contains("metadata-0.flac"));

}

TEST_F(PlaylistManagerTest, SaveRestoringPlaylistWritesRestoredItems) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Restored1"_s) << MakeStreamItem(u"Restored2"_s));
  playlist->SavePending();
  ASSERT_EQ(2, WaitForSavedItems(id).count());

  RestartPlaylistManager();
  playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(playlist->is_restoring());

  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  WaitForRestoreFinished(playlist);
  ASSERT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));

  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QString data = QString::fromUtf8(file.readAll());
  EXPECT_TRUE(data.contains("http://example.com/Restored1"_L1)) << data.toStdString();
  EXPECT_TRUE(data.contains("http://example.com/Restored2"_L1)) << data.toStdString();

}

TEST_F(PlaylistManagerTest, SaveRestoringPlaylistBeforeClosingOrClearingWritesAllItems) {

  WaitForOpenPlaylistsRestored();
  // The last playlist can't be closed.
  const int other_id = playlist_manager_->current_id();

  enum class Action {
    Close,
    ClearAfterSaving,
    ClearBeforeSaving,
  };
  for (const Action action : {Action::Close, Action::ClearAfterSaving, Action::ClearBeforeSaving}) {
    SCOPED_TRACE(static_cast<int>(action));
    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    ASSERT_NE(other_id, id);
    WaitForOpenPlaylistsRestored();
    playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Restored"_s));
    playlist_manager_->current()->SavePending();
    ASSERT_EQ(1, WaitForSavedItems(id).count());

    RestartPlaylistManager();
    Playlist *playlist = playlist_manager_->playlist(id);
    ASSERT_NE(nullptr, playlist);
    ASSERT_TRUE(playlist->is_restoring());
    if (action == Action::ClearBeforeSaving) playlist->Clear();
    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));

    const QString filename = temp_dir_.filePath(u"saved%1.m3u"_s.arg(static_cast<int>(action)));
    playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
    if (action == Action::Close) {
      ASSERT_TRUE(playlist_manager_->Close(id));
    }
    else if (action == Action::ClearAfterSaving) {
      playlist->Clear();
    }

    EXPECT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));
    QFile file(filename);
    EXPECT_TRUE(file.open(QIODevice::ReadOnly));
    const QString data = QString::fromUtf8(file.readAll());
    const qsizetype restored_position = data.indexOf("http://example.com/Restored"_L1);
    const qsizetype added_position = data.indexOf("http://example.com/Added"_L1);
    EXPECT_NE(-1, added_position) << data.toStdString();
    if (action == Action::ClearBeforeSaving) {
      EXPECT_EQ(-1, restored_position) << data.toStdString();
    }
    else {
      EXPECT_NE(-1, restored_position) << data.toStdString();
      EXPECT_LT(restored_position, added_position) << data.toStdString();
    }
    ASSERT_TRUE(QTest::qWaitFor([this]() {
      const QList<Playlist*> open_playlists = playlist_manager_->GetAllPlaylists();
      return std::none_of(open_playlists.begin(), open_playlists.end(), [](const Playlist *open_playlist) { return open_playlist->is_restoring(); });
    }, 5000));
  }

}

TEST_F(PlaylistManagerTest, ClosedFavoritePlaylistIsKeptUntilSongsBeingAddedAreSaved) {

  // Generates a stream item when the test lets it.
  class WaitingGenerator : public PlaylistGenerator {
   public:
    explicit WaitingGenerator(QSemaphore *semaphore) : semaphore_(semaphore) {}
    Type type() const override { return Type::Query; }
    void Load(const QByteArray &data) override { Q_UNUSED(data) }
    QByteArray Save() const override { return QByteArray(); }
    PlaylistItemPtrList Generate() override {
      semaphore_->acquire();
      return PlaylistItemPtrList() << MakeStreamItem(u"Generated"_s);
    }

   private:
    QSemaphore *semaphore_;
  };

  for (const bool exiting : {false, true}) {
    SCOPED_TRACE(exiting);
    const int id = AddPlaylistWithPendingItem(true);
    if (HasFatalFailure()) return;
    QPointer<Playlist> playlist = playlist_manager_->playlist(id);

    QSemaphore semaphore;
    const auto finish_generating = qScopeGuard([&semaphore]() {
      semaphore.release();
      QThreadPool::globalInstance()->waitForDone(10000);
    });
    playlist->InsertSmartPlaylist(make_shared<WaitingGenerator>(&semaphore));
    ASSERT_TRUE(playlist_manager_->Close(id));
    QSignalSpy saved(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
    if (exiting) playlist_manager_->SavePendingPlaylistsAsync();

    // The first write can finish while generation is still blocked.
    ASSERT_TRUE(QTest::qWaitFor([this, id]() { return SavedTitles(id) == QStringList(u"Added"_s); }, 5000));
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    ASSERT_FALSE(playlist.isNull());
    EXPECT_TRUE(playlist->has_pending_inserts());
    EXPECT_TRUE(saved.isEmpty());

    semaphore.release();
    ASSERT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 10000));
    EXPECT_EQ(exiting ? 1 : 0, saved.count());
    EXPECT_EQ(QStringList({u"Added"_s, u"Generated"_s}), SavedTitles(id));
  }

}

TEST_F(PlaylistManagerTest, ClosingRestoringPlaylistAsksBeforeDeleting) {

  Settings settings;
  settings.beginGroup(PlaylistSettings::kSettingsGroup);
  const QVariant old_warning = settings.value(PlaylistSettings::kWarnClosePlaylist);
  const auto settings_guard = qScopeGuard([&settings, &old_warning]() {
    if (old_warning.isValid()) settings.setValue(PlaylistSettings::kWarnClosePlaylist, old_warning);
    else settings.remove(PlaylistSettings::kWarnClosePlaylist);
  });
  settings.setValue(PlaylistSettings::kWarnClosePlaylist, true);
  settings.sync();

  // The last playlist can't be closed.
  WaitForOpenPlaylistsRestored();
  const int other_id = playlist_manager_->current_id();

  enum class State {
    Restoring,
    RestoringFavorite,
    ClearedWhileRestoring,
    RestoreFailed,
  };
  for (const State state : {State::Restoring, State::RestoringFavorite, State::ClearedWhileRestoring, State::RestoreFailed}) {
    SCOPED_TRACE(static_cast<int>(state));
    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    ASSERT_NE(other_id, id);
    WaitForOpenPlaylistsRestored();
    if (state == State::RestoringFavorite) playlist_manager_->Favorite(id, true);
    playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Song"_s));
    playlist_manager_->current()->SavePending();
    ASSERT_EQ(1, WaitForSavedItems(id).count());

    if (state == State::RestoreFailed) {
      RestartWithFailedRestore();
      SetPlaylistItemsReadable(true);
    }
    else {
      RestartPlaylistManager();
    }
    Playlist *playlist = playlist_manager_->playlist(id);
    ASSERT_NE(nullptr, playlist);
    ASSERT_EQ(state != State::RestoreFailed, playlist->is_restoring());
    if (state == State::ClearedWhileRestoring) playlist->Clear();

    PlaylistTabBar tab_bar;
    tab_bar.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
    tab_bar.InsertTab(other_id, 0, u"First"_s, false);
    tab_bar.InsertTab(id, 1, u"Second"_s, state == State::RestoringFavorite);
    QSignalSpy close_spy(&tab_bar, &PlaylistTabBar::Close);

    // Cancels the question, if there is one.
    bool asked = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &timer, [&asked]() {
      if (QMessageBox *message_box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
        asked = true;
        message_box->reject();
      }
    });
    timer.start(10);

    Q_EMIT tab_bar.tabCloseRequested(1);
    const bool should_ask = state == State::Restoring || state == State::RestoreFailed;
    EXPECT_EQ(should_ask, asked);
    EXPECT_EQ(should_ask ? 0 : 1, close_spy.count());
    timer.stop();

    ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->is_restoring(); }, 5000));
    ASSERT_TRUE(playlist_manager_->Close(id));
  }

}

TEST_F(PlaylistManagerTest, RecoveryKeepsNewerPlaybackAndDynamicHistory) {

  enum class Action { None, Play, Finish, Retry, Dynamic, DisableDynamic, InvalidSavedRow };
  for (const Action action : {Action::None, Action::Play, Action::Finish, Action::Retry, Action::Dynamic, Action::DisableDynamic, Action::InvalidSavedRow}) {
    SCOPED_TRACE(static_cast<int>(action));
    WaitForOpenPlaylistsRestored();
    const int id = playlist_manager_->current_id();
    PlaylistItemSaveDataList items;
    for (const QString &title : {u"One"_s, u"Two"_s, u"Three"_s}) items << MakeStreamItem(title)->CreateSaveData();
    PlaylistGeneratorPtr generator;
    if (action == Action::Dynamic || action == Action::DisableDynamic) {
      generator = make_shared<PlaylistQueryGenerator>();
      generator->set_collection_backend(collection_backend_);
    }
    playlist_backend_->SavePlaylist(id, items, action == Action::InvalidSavedRow ? 3 : 1, generator);
    const bool retry = action == Action::Retry || action == Action::DisableDynamic;
    if (retry) {
      ASSERT_NO_FATAL_FAILURE(RestartWithFailedRestore());
      ASSERT_NO_FATAL_FAILURE(SetPlaylistItemsReadable(true));
    }
    else {
      RestartPlaylistManager();
    }

    Playlist *playlist = playlist_manager_->playlist(id);
    ASSERT_TRUE(playlist->has_unrestored_items());
    playlist->InsertItems({MakeStreamItem(u"Added"_s)});
    const bool played = action != Action::None && action != Action::InvalidSavedRow;
    if (played) playlist->set_current_row(0);
    if (action == Action::Finish) {
      playlist->set_current_row(-1);
      playlist->reset_last_played();
    }
    if (action == Action::DisableDynamic) playlist->TurnOffDynamicPlaylist();
    if (retry) playlist->SavePending();
    ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->has_unrestored_items(); }, 5000));

    QStringList expected{u"One"_s, u"Two"_s, u"Three"_s, u"Added"_s};
    int last = 3;
    if (action == Action::None) last = 1;
    else if (action == Action::Finish || action == Action::InvalidSavedRow) last = -1;
    else if (action == Action::Dynamic) {
      // The unplayed third song stays after the new end of the history.
      expected.move(3, 2);
      last = 2;
      EXPECT_EQ(3, playlist->dynamic_history_length());
    }
    EXPECT_EQ(action == Action::Dynamic, playlist->is_dynamic());
    EXPECT_EQ(last, playlist->last_played_row());
    if (played) {
      EXPECT_EQ(last, playlist->current_row());
    }
    playlist->SavePending();
    QCoreApplication::processEvents();
    EXPECT_EQ(expected, SavedTitles(id));
    EXPECT_EQ(last, playlist_backend_->GetPlaylist(id).last_played);
  }

}

TEST_F(PlaylistManagerTest, FailedRestoreKeepsSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  Playlist *playlist = playlist_manager_->playlist(id);
  EXPECT_TRUE(playlist->has_unrestored_items());

  // The playlist is restored again before it's saved, and not saved when that fails too.
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  playlist->SavePending();
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->is_restoring(); }, 5000));
  EXPECT_TRUE(playlist->has_unrestored_items());
  EXPECT_FALSE(playlist->has_pending_save());
  EXPECT_EQ(1, playlist->rowCount());

  SetPlaylistItemsReadable(true);
  EXPECT_EQ(QStringList() << u"Saved"_s, SavedTitles(id));

  // The changes made before are saved too.
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));
  playlist->SavePending();
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->has_unrestored_items(); }, 5000));
  EXPECT_EQ(3, playlist->rowCount());
  playlist->SavePending();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"Saved"_s << u"Added"_s << u"Added later"_s, SavedTitles(id));

}

void PlaylistManagerTest::CheckRetryOnCloseOrExit(const bool in_flight) {

  for (const bool exiting : {false, true}) {
    for (const bool readable : {false, true}) {
      SCOPED_TRACE(exiting);
      SCOPED_TRACE(readable);
      int id = -1;
      ASSERT_NO_FATAL_FAILURE(AddPlaylistWithFailedRestore(id));
      const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
      QSignalSpy restored(playlist.data(), &Playlist::RestoreDone);
      playlist->InsertItems({MakeStreamItem(u"Added"_s)});

      // Flush the autosave while the database is still unreadable. No further edit restarts the timer.
      playlist->SavePending();
      if (in_flight) {
        // The worker has failed to read the saved rows, but the result has not reached the playlist yet.
        ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
        ASSERT_TRUE(playlist->is_restoring());
        ASSERT_EQ(0, restored.count());
      }
      else {
        ASSERT_TRUE(QTest::qWaitFor([&restored]() { return restored.count() == 1; }, 5000));
      }
      ASSERT_TRUE(playlist->has_unrestored_items());
      ASSERT_FALSE(playlist->has_pending_save());
      if (readable) {
        ASSERT_NO_FATAL_FAILURE(SetPlaylistItemsReadable(true));
      }

      QSignalSpy saved(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
      if (exiting) {
        playlist_manager_->SavePendingPlaylistsAsync();
        ASSERT_TRUE(QTest::qWaitFor([&saved]() { return saved.count() == 1; }, 5000));
      }
      else {
        ASSERT_TRUE(playlist_manager_->Close(id));
        ASSERT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));
      }
      QCoreApplication::processEvents();
      EXPECT_EQ(2, restored.count());
      EXPECT_EQ(exiting ? 1 : 0, saved.count());
      if (!readable) {
        ASSERT_NO_FATAL_FAILURE(SetPlaylistItemsReadable(true));
      }
      EXPECT_EQ(readable ? QStringList({u"Saved"_s, u"Added"_s}) : QStringList(u"Saved"_s), SavedTitles(id));
      RestartPlaylistManager();
      WaitForOpenPlaylistsRestored();
    }
  }

}

TEST_F(PlaylistManagerTest, ClosingOrExitingRetriesAnEarlierFailedSaveOnlyOnce) {
  CheckRetryOnCloseOrExit(false);
}

TEST_F(PlaylistManagerTest, ClosingOrExitingWhileAnAutosaveRetryIsStillInFlight) {
  CheckRetryOnCloseOrExit(true);
}

TEST_F(PlaylistManagerTest, FailedHeaderReadDoesNotDuplicateSongsAfterRetry) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  playlist_manager_->current()->InsertItems({MakeStreamItem(u"Saved"_s)});
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(1, WaitForSavedItems(id).size());

  // The worker has already read the items, but the UI still needs the playlist header.
  RestartPlaylistManager();
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(playlist->is_restoring());
  ASSERT_TRUE(ExecSql(u"ALTER TABLE playlists RENAME TO hidden_playlists"_s));
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->is_restoring(); }, 5000));
  EXPECT_TRUE(playlist->has_unrestored_items());
  EXPECT_EQ(0, playlist->rowCount());
  ASSERT_TRUE(ExecSql(u"ALTER TABLE hidden_playlists RENAME TO playlists"_s));

  playlist->InsertItems({MakeStreamItem(u"Added"_s)});
  playlist->SavePending();
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->has_unrestored_items(); }, 5000));
  EXPECT_EQ(2, playlist->rowCount());
  playlist->SavePending();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList({u"Saved"_s, u"Added"_s}), SavedTitles(id));

}

TEST_F(PlaylistManagerTest, ClosingPlaylistWithFailedRestoreKeepsSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
  SetPlaylistItemsReadable(true);

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  ASSERT_TRUE(playlist_manager_->Close(id));
  EXPECT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));
  EXPECT_EQ(QStringList() << u"Saved"_s << u"Added"_s, SavedTitles(id));

}

TEST_F(PlaylistManagerTest, ClosingPlaylistWhichStillFailsToRestoreKeepsSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  ASSERT_TRUE(playlist_manager_->Close(id));
  EXPECT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));
  SetPlaylistItemsReadable(true);
  EXPECT_EQ(QStringList() << u"Saved"_s, SavedTitles(id));

}

TEST_F(PlaylistManagerTest, ExitingWithFailedRestoreKeepsSavedItems) {

  for (const bool readable : {false, true}) {
    SCOPED_TRACE(readable);
    int id = -1;
    AddPlaylistWithFailedRestore(id);
    if (HasFatalFailure()) return;
    if (readable) SetPlaylistItemsReadable(true);

    playlist_manager_->playlist(id)->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    QSignalSpy saved_spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
    playlist_manager_->SavePendingPlaylistsAsync();
    EXPECT_TRUE(QTest::qWaitFor([&saved_spy]() { return saved_spy.count() == 1; }, 5000));
    QCoreApplication::processEvents();
    if (!readable) SetPlaylistItemsReadable(true);
    EXPECT_EQ(readable ? QStringList({u"Saved"_s, u"Added"_s}) : QStringList(u"Saved"_s), SavedTitles(id));
    RestartPlaylistManager();
  }

}

TEST_F(PlaylistManagerTest, ClearingPlaylistWithFailedRestoreRemovesSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  SetPlaylistItemsReadable(true);
  Playlist *playlist = playlist_manager_->playlist(id);

  playlist->Clear();
  EXPECT_FALSE(playlist->has_unrestored_items());
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  playlist->SavePending();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"Added"_s, SavedTitles(id));

}

TEST_F(PlaylistManagerTest, SavingPlaylistWithFailedRestoreToFile) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  playlist_manager_->playlist(id)->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));

  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  // A failed export must leave an existing file byte-for-byte intact.
  const QByteArray previous("#EXTM3U\nhttp://example.com/Previous\n");
  QFile existing(filename);
  ASSERT_TRUE(existing.open(QIODevice::WriteOnly));
  ASSERT_EQ(previous.size(), existing.write(previous));
  existing.close();
  QSignalSpy errors(&*database_, &Database::Error);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(QTest::qWaitFor([&errors]() { return !errors.isEmpty(); }, 5000));
  QCoreApplication::processEvents();
  ASSERT_TRUE(existing.open(QIODevice::ReadOnly));
  EXPECT_EQ(previous, existing.readAll());
  existing.close();

  SetPlaylistItemsReadable(true);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(QTest::qWaitFor([&filename]() {
    QFile result(filename);
    return result.open(QIODevice::ReadOnly) && result.readAll().contains("http://example.com/Added");
  }, 5000));
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QString data = QString::fromUtf8(file.readAll());
  EXPECT_TRUE(data.contains("http://example.com/Saved"_L1)) << data.toStdString();
  EXPECT_TRUE(data.contains("http://example.com/Added"_L1)) << data.toStdString();

}

TEST_F(PlaylistManagerTest, PlaylistWhichCannotBeOpenedIsNotMadeCurrent) {

  WaitForOpenPlaylistsRestored();
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  playlist_manager_->Favorite(second_id, true);
  ASSERT_TRUE(playlist_manager_->Close(second_id));
  ASSERT_EQ(first_id, playlist_manager_->current_id());

  QSignalSpy spy_error(&*playlist_manager_, &PlaylistManager::Error);
  QSignalSpy spy_current_changed(&*playlist_manager_, &PlaylistManager::CurrentChanged);

  // The playlist can't be read.
  ASSERT_TRUE(ExecSql(u"ALTER TABLE playlists RENAME TO hidden_playlists"_s));
  playlist_manager_->SetCurrentOrOpen(second_id);
  ASSERT_TRUE(ExecSql(u"ALTER TABLE hidden_playlists RENAME TO playlists"_s));
  EXPECT_EQ(1, spy_error.count());

  // The playlist doesn't exist.
  playlist_manager_->SetCurrentOrOpen(second_id + 100);
  EXPECT_EQ(2, spy_error.count());

  EXPECT_EQ(0, spy_current_changed.count());
  EXPECT_EQ(first_id, playlist_manager_->current_id());
  EXPECT_NE(nullptr, playlist_manager_->current());
  EXPECT_EQ(QList<int>() << first_id, playlist_manager_->playlist_ids());

  // It's opened when it can be read again.
  playlist_manager_->SetCurrentOrOpen(second_id);
  EXPECT_EQ(2, spy_error.count());
  EXPECT_EQ(second_id, playlist_manager_->current_id());
  ASSERT_NE(nullptr, playlist_manager_->current());
  WaitForOpenPlaylistsRestored();

}

TEST_F(PlaylistManagerTest, AlbumPreviewsKeepRealTabOrderAndSelectionAfterFailedOpen) {

  WaitForOpenPlaylistsRestored();
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Favorite"_s);
  const int closed_id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  ASSERT_NE(first_id, second_id);
  ASSERT_NE(second_id, closed_id);
  playlist_manager_->Favorite(closed_id, true);
  ASSERT_TRUE(playlist_manager_->Close(closed_id));
  playlist_manager_->SetCurrentPlaylist(second_id);

  // An album playing in the background and a different preview both have temporary IDs.
  Playlist *playing = playlist_manager_->ShowAlbum({MakeStreamItem(u"Playing"_s)->OriginalMetadata()}, u"Playing"_s);
  playlist_manager_->SetActiveToCurrent();
  Playlist *preview = playlist_manager_->ShowAlbum({MakeStreamItem(u"Browsing"_s)->OriginalMetadata()}, u"Browsing"_s);
  ASSERT_LT(playing->id(), -1);
  ASSERT_LT(preview->id(), -1);
  ASSERT_NE(playing->id(), preview->id());
  const QString preview_file = temp_dir_.filePath(u"preview.m3u"_s);
  playlist_manager_->Save(preview->id(), u"Browsing"_s, preview_file, PlaylistSettings::PathType::Absolute);
  playlist_manager_->ChangePlaylistOrder({preview->id(), second_id, playing->id(), first_id});
  playlist_manager_->ChangePlaylistOrder({preview->id(), playing->id()});
  const PlaylistBackend::PlaylistList ordered = playlist_backend_->GetAllOpenPlaylists();
  ASSERT_EQ(2, ordered.size());
  EXPECT_EQ(second_id, ordered.at(0).id);
  EXPECT_EQ(first_id, ordered.at(1).id);

  ASSERT_TRUE(ExecSql(u"ALTER TABLE playlists RENAME TO hidden_playlists"_s));
  playlist_manager_->SetCurrentOrOpen(closed_id);
  ASSERT_TRUE(ExecSql(u"ALTER TABLE hidden_playlists RENAME TO playlists"_s));
  EXPECT_EQ(preview, playlist_manager_->current());
  EXPECT_EQ(second_id, playlist_manager_->last_playlist_id());
  playlist_manager_->ShowPlaylists();
  EXPECT_EQ(second_id, playlist_manager_->current_id());
  playlist_manager_->SetCurrentPlaylist(preview->id());
  ASSERT_TRUE(playlist_manager_->Close(second_id));
  EXPECT_EQ(first_id, playlist_manager_->last_playlist_id());
  EXPECT_FALSE(playlist_manager_->Close(first_id));
  playlist_manager_->ChangePlaylistOrder({playing->id(), first_id, preview->id()});
  QSignalSpy saved(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  ASSERT_TRUE(QTest::qWaitFor([&saved]() { return saved.size() == 1; }, 5000));
  QCoreApplication::processEvents();
  EXPECT_FALSE(QFile::exists(preview_file));
  {
    QMutexLocker locker(database_->Mutex());
    QSqlQuery query(database_->Connect());
    ASSERT_TRUE(query.exec(u"SELECT ROWID, ui_order FROM playlists WHERE ui_order >= 0"_s));
    ASSERT_TRUE(query.next());
    EXPECT_EQ(first_id, query.value(0).toInt());
    EXPECT_EQ(0, query.value(1).toInt());
    EXPECT_FALSE(query.next());
    ASSERT_TRUE(query.exec(u"SELECT 1 FROM playlists WHERE ROWID < 0 UNION ALL SELECT 1 FROM playlist_items WHERE playlist < 0"_s));
    EXPECT_FALSE(query.next());
  }

  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  EXPECT_EQ(QList<int>{first_id}, playlist_manager_->playlist_ids());
  EXPECT_EQ(first_id, playlist_manager_->current_id());
  EXPECT_EQ(first_id, playlist_manager_->last_playlist_id());

}

TEST_F(PlaylistManagerTest, FailedFavoriteChangeKeepsSavedState) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  QSignalSpy changed(&*playlist_manager_, &PlaylistManager::PlaylistFavorited);
  for (const bool saved : {false, true}) {
    playlist_manager_->Favorite(id, saved);
    ASSERT_EQ(saved, playlist_manager_->current()->is_favorite());
    ASSERT_TRUE(ExecSql(u"CREATE TRIGGER reject_star BEFORE UPDATE OF is_favorite ON playlists BEGIN SELECT RAISE(ABORT, 'write failed'); END"_s));
    changed.clear();
    playlist_manager_->Favorite(id, !saved);
    ASSERT_EQ(1, changed.count());
    EXPECT_EQ(saved, changed.first().at(1).toBool());
    EXPECT_EQ(saved, playlist_manager_->current()->is_favorite());
    EXPECT_EQ(saved, playlist_backend_->GetPlaylist(id).favorite);
    ASSERT_TRUE(ExecSql(u"DROP TRIGGER reject_star"_s));
  }

}

TEST_F(PlaylistManagerTest, FailedCreationNeverReplacesTheCurrentPlaylist) {

  WaitForOpenPlaylistsRestored();
  Playlist *original = playlist_manager_->current();
  original->InsertItems({MakeStreamItem(u"Keep"_s)});
  ASSERT_TRUE(ExecSql(u"CREATE TRIGGER reject_playlist BEFORE INSERT ON playlists BEGIN SELECT RAISE(ABORT, 'write failed'); END"_s));
  QSignalSpy errors(&*playlist_manager_, &PlaylistManager::Error);
  EXPECT_FALSE(playlist_manager_->New(u"New"_s));
  auto generator = make_shared<PlaylistQueryGenerator>();
  generator->set_name(u"Smart"_s);
  playlist_manager_->PlaySmartPlaylist(generator, true, true);
  EXPECT_EQ(2, errors.count());
  ASSERT_EQ(original, playlist_manager_->current());
  ASSERT_EQ(1, original->rowCount());
  EXPECT_EQ(u"Keep"_s, original->item_at(0)->OriginalMetadata().title());
  EXPECT_FALSE(original->has_pending_inserts());
  ASSERT_TRUE(ExecSql(u"DROP TRIGGER reject_playlist"_s));
  EXPECT_TRUE(playlist_manager_->New(u"Available"_s));
  EXPECT_NE(original, playlist_manager_->current());
  WaitForOpenPlaylistsRestored();

}

TEST_F(PlaylistManagerTest, StartupWithoutPlaylistStorageAllowsTemporaryFileExport) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  playlist_manager_->current()->InsertItems({MakeStreamItem(u"Saved"_s)});
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(1, WaitForSavedItems(id).size());
  ASSERT_TRUE(ExecSql(u"ALTER TABLE playlists RENAME TO hidden_playlists"_s));
  RestartPlaylistManager();
  Playlist *temporary = playlist_manager_->current();
  ASSERT_NE(nullptr, temporary);
  EXPECT_EQ(temporary, playlist_manager_->active());
  EXPECT_FALSE(playlist_manager_->IsAlbumPlaylist(temporary->id()));
  EXPECT_LT(temporary->id(), -1);
  temporary->InsertItems({MakeStreamItem(u"Unsaved"_s)});
  EXPECT_FALSE(temporary->has_pending_save());
  QFile file(temp_dir_.filePath(u"temporary.m3u"_s));
  playlist_manager_->Save(temporary->id(), u"Temporary"_s, file.fileName(), PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  EXPECT_TRUE(file.readAll().contains("http://example.com/Unsaved"));
  playlist_manager_->ShowAlbum({MakeStreamItem(u"Preview"_s)->EffectiveMetadata()}, u"Preview"_s);
  playlist_manager_->ShowPlaylists();
  EXPECT_EQ(temporary, playlist_manager_->current());
  ASSERT_TRUE(ExecSql(u"ALTER TABLE hidden_playlists RENAME TO playlists"_s));
  playlist_manager_->ChangePlaylistOrder(playlist_manager_->playlist_ids());
  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  EXPECT_EQ(QList<int>{id}, playlist_manager_->playlist_ids());
  EXPECT_EQ(QStringList(u"Saved"_s), SavedTitles(id));

}

TEST_F(PlaylistManagerTest, PlaylistsWhichCouldNotBeReadAreNotClosed) {

  const auto save_order = [this]() { playlist_manager_->ChangePlaylistOrder(playlist_manager_->playlist_ids()); };

  // There are two open playlists and a closed favorite playlist.
  WaitForOpenPlaylistsRestored();
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Closed"_s);
  const int closed_id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  playlist_manager_->Favorite(closed_id, true);
  save_order();
  ASSERT_TRUE(playlist_manager_->Close(closed_id));
  save_order();
  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  ASSERT_EQ(QList<int>() << first_id << second_id, playlist_manager_->playlist_ids());

  // A missing favorite flag blocks reading the tab list but allows creating a fallback playlist.
  QSignalSpy spy_error(&*database_, &Database::Error);
  ASSERT_TRUE(ExecSql(u"ALTER TABLE playlists RENAME COLUMN is_favorite TO hidden_is_favorite"_s));
  RestartPlaylistManager();
  EXPECT_GT(spy_error.count(), 0);
  const int new_id = playlist_manager_->current_id();
  ASSERT_EQ(QList<int>() << new_id, playlist_manager_->playlist_ids());
  ASSERT_TRUE(QTest::qWaitFor([this, new_id]() { return !playlist_manager_->playlist(new_id)->is_restoring(); }, 5000));
  save_order();
  ASSERT_TRUE(ExecSql(u"ALTER TABLE playlists RENAME COLUMN hidden_is_favorite TO is_favorite"_s));

  // They are opened when they can be read again, and the closed playlist is still closed.
  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  EXPECT_EQ(QList<int>() << first_id << second_id << new_id, playlist_manager_->playlist_ids());

}

}  // namespace
