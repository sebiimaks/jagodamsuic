/*
 * Jagoda Music Player
 * Copyright 2026, jagodamsuic contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "config.h"

#include <memory>

#include <QElapsedTimer>
#include <QDir>
#include <QImage>
#include <QItemSelectionModel>
#include <QLinearGradient>
#include <QPainter>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QTimer>
#include <QTimeLine>

#include "gtest_include.h"
#include "mock_settingsprovider.h"
#include "constants/coverssettings.h"
#include "core/database.h"
#include "core/settings.h"
#include "core/stylesheetloader.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "collection/collectionbackend.h"
#include "collection/collectionfilter.h"
#include "collection/collectionmanager.h"
#include "collection/collectionmodel.h"
#include "collection/collectiontreeview.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/currentalbumcoverloader.h"
#include "playlist/albummodecontroller.h"
#include "playlist/playlist.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistcontainer.h"
#include "playlist/playlistmanager.h"
#include "playlist/playlistsequence.h"
#include "playlist/playlistview.h"
#include "tagger/taggerclient.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;
using std::make_unique;

class AlbumTestTree : public CollectionTreeView {
 public:
  explicit AlbumTestTree(CollectionModel *model) {
    SetCollectionModel(model);
    setModel(model->filter());
  }

 protected:
  QString EmptyTitleText() const override { return QString(); }
  QString EmptyText() const override { return QString(); }
  void EmptyClicked() override {}
};

class AlbumModeControllerTest : public ::testing::Test {
 protected:
  template <typename Condition>
  static bool WaitFor(Condition condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return condition();
  }

  void SetUp() override {
    ASSERT_TRUE(temp_.isValid());
    Settings settings;
    settings.setValue(u"Playlist/view_mode"_s, static_cast<int>(PlaylistContainer::ViewMode::Playlists));
    task_manager_ = make_shared<TaskManager>();
    tagger_ = make_shared<TaggerClient>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_.filePath(u"album-test.db"_s));
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable),
                   QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    covers_ = make_shared<AlbumCoverLoader>(tagger_);
    auto playlist_backend = make_shared<PlaylistBackend>(database_, tagger_, backend_);
    auto playing_cover = make_shared<CurrentAlbumCoverLoader>(covers_);
    manager_ = make_shared<PlaylistManager>(task_manager_, tagger_, make_shared<UrlHandlers>(), playlist_backend, backend_, playing_cover);
    sequence_ = make_unique<PlaylistSequence>(nullptr, new DummySettingsProvider);
    container_ = make_unique<PlaylistContainer>();
    container_->SetManager(manager_);
    manager_->Init(sequence_.get(), container_.get());
    ASSERT_TRUE(WaitFor([this]() { return !manager_->current()->is_restoring(); }));
    regular_id_ = manager_->current_id();
    model_ = make_unique<CollectionModel>(backend_, nullptr);
    tree_ = make_unique<AlbumTestTree>(model_.get());
    controller_ = make_unique<AlbumModeController>(model_.get(), tree_.get(), container_.get(), manager_, covers_);

    SongList songs;
    songs << MakeSong(1, u"A"_s, 1) << MakeSong(2, u"A"_s, 2) << MakeSong(3, u"B"_s, 1);
    model_->AddReAddOrUpdate(songs);
    ASSERT_TRUE(WaitFor([this]() { return model_->IndexOfSong(3).isValid(); }));
  }

  void TearDown() override {
    controller_.reset();
    tree_.reset();
    model_.reset();
    container_.reset();
    manager_.reset();
    sequence_.reset();
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    covers_.reset();
    backend_.reset();
    database_->Close();
    database_.reset();
  }

  Song MakeSong(const int id, const QString &album, const int track) const {
    Song song(Song::Source::Collection);
    song.Init(QStringLiteral("Track %1").arg(id), u"Artist"_s, album, 1000000000);
    song.set_id(id);
    song.set_albumartist(u"Artist"_s);
    song.set_disc(1);
    song.set_track(track);
    song.set_directory_id(1);
    song.set_url(QUrl::fromLocalFile(temp_.filePath(QStringLiteral("%1.flac").arg(id))));
    return song;
  }

  QModelIndex SongIndex(const int id) const {
    return model_->filter()->mapFromSource(model_->IndexOfSong(id));
  }

  void Select(const int id, const bool album = true) {
    QModelIndex index = SongIndex(id);
    ASSERT_TRUE(index.isValid());
    if (album) index = index.parent();
    tree_->setCurrentIndex(index);
    RefreshNow();
  }

  void EnterAlbum() { container_->SetViewMode(PlaylistContainer::ViewMode::Album); }
  void RefreshNow() { controller_->Refresh(); }
  quint64 CoverRequest() const { return controller_->cover_request_id_; }
  int CoverSongId() const { return controller_->has_cover_song_ ? controller_->cover_song_.id() : -1; }
  void SendCover(const quint64 id, const QColor &color) {
    QImage image(32, 32, QImage::Format_RGB32);
    image.fill(color);
    Q_EMIT covers_->AlbumCoverLoaded(id, AlbumCoverLoaderResult(true, AlbumCoverLoaderResult::Type::Manual, AlbumCoverImageResult(image)));
  }

  static QList<int> SongIds(Playlist *playlist) {
    QList<int> ids;
    for (const Song &song : playlist->GetAllSongs()) ids << song.id();
    return ids;
  }

  QTemporaryDir temp_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<TaggerClient> tagger_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> backend_;
  SharedPtr<AlbumCoverLoader> covers_;
  SharedPtr<PlaylistManager> manager_;
  std::unique_ptr<PlaylistSequence> sequence_;
  std::unique_ptr<PlaylistContainer> container_;
  std::unique_ptr<CollectionModel> model_;
  std::unique_ptr<AlbumTestTree> tree_;
  std::unique_ptr<AlbumModeController> controller_;
  int regular_id_ = -1;
};

TEST_F(AlbumModeControllerTest, SelectingAlbumShowsFullContentsWithoutPlayingOrChangingSavedPlaylist) {
  QSignalSpy play(controller_.get(), &AlbumModeController::PlayRequested);
  Select(1);
  EnterAlbum();
  EXPECT_EQ(QList<int>({1, 2}), SongIds(manager_->current()));
  EXPECT_EQ(regular_id_, manager_->active_id());
  EXPECT_EQ(QList<int>({regular_id_}), manager_->playlist_ids());
  EXPECT_FALSE(tree_->add_on_double_click());
  EXPECT_EQ(0, play.count());
  Select(3);
  EXPECT_EQ(QList<int>({3}), SongIds(manager_->current()));
  container_->SetViewMode(PlaylistContainer::ViewMode::Playlists);
  EXPECT_EQ(regular_id_, manager_->current_id());
  EXPECT_TRUE(tree_->add_on_double_click());
  EXPECT_EQ(0, manager_->current()->rowCount());
}

TEST_F(AlbumModeControllerTest, ActivatingCollectionTrackUsesItsAlbumRowWithoutAppending) {
  Select(2, false);
  EnterAlbum();
  QSignalSpy play(controller_.get(), &AlbumModeController::PlayRequested);
  QSignalSpy append(tree_.get(), &AutoExpandingTreeView::AddToPlaylistSignal);
  Q_EMIT tree_->doubleClicked(SongIndex(2));
  ASSERT_EQ(1, play.count());
  const QModelIndex index = qvariant_cast<QModelIndex>(play.first().first());
  EXPECT_EQ(manager_->current(), index.model());
  EXPECT_EQ(1, index.row());
  EXPECT_EQ(QList<int>({1, 2}), SongIds(manager_->current()));
  EXPECT_EQ(0, append.count());

  play.clear();
  QTest::keyClick(tree_.get(), Qt::Key_Return);
  ASSERT_EQ(1, play.count());
  EXPECT_EQ(1, qvariant_cast<QModelIndex>(play.first().first()).row());
  EXPECT_EQ(0, append.count());
}

TEST_F(AlbumModeControllerTest, BrowsingAnotherAlbumRetainsActiveSnapshotAndClickingSameSelectionReturnsToIt) {
  Select(1);
  EnterAlbum();
  manager_->SetActiveToCurrent();
  const int playing_album = manager_->active_id();
  Select(3);
  EXPECT_EQ(playing_album, manager_->active_id());
  EXPECT_EQ(QList<int>({1, 2}), SongIds(manager_->active()));
  manager_->SetCurrentPlaylist(playing_album);
  EXPECT_EQ(QList<int>({1, 2}), SongIds(manager_->current()));
  // The selection on the left is already B; clicking it emits no currentChanged signal.
  Q_EMIT tree_->clicked(tree_->currentIndex());
  RefreshNow();
  EXPECT_EQ(QList<int>({3}), SongIds(manager_->current()));
  EXPECT_EQ(playing_album, manager_->active_id());
}

TEST_F(AlbumModeControllerTest, LateCoverCompletionCannotReplaceAnotherAlbumOrRestoreExitedMode) {
  Select(1);
  EnterAlbum();
  const quint64 first = CoverRequest();
  ASSERT_NE(0, first);
  Select(3);
  const quint64 second = CoverRequest();
  ASSERT_NE(0, second);
  ASSERT_NE(first, second);
  SendCover(first, Qt::red);
  EXPECT_EQ(second, CoverRequest());
  SendCover(second, Qt::blue);
  EXPECT_EQ(0, CoverRequest());
  Select(1);
  const quint64 third = CoverRequest();
  ASSERT_NE(0, third);
  container_->SetViewMode(PlaylistContainer::ViewMode::Playlists);
  SendCover(third, Qt::green);
  EXPECT_EQ(0, CoverRequest());
  EXPECT_EQ(PlaylistContainer::ViewMode::Playlists, container_->view_mode());
  EXPECT_EQ(regular_id_, manager_->current_id());
}

TEST_F(AlbumModeControllerTest, ChoosesEnabledArtworkAndRefreshesItWithoutAlbumRows) {
  const QString key = QLatin1String(CoversSettings::kSettingsGroup) + u'/' + QLatin1String(CoversSettings::kTypes);
  const QVariant previous = Settings().value(key);
  const auto restore = qScopeGuard([key, previous]() {
    if (previous.isValid()) Settings().setValue(key, previous);
    else Settings().remove(key);
  });
  Settings().setValue(key, QStringList{u"art_manual"_s, u"art_automatic"_s});
  model_->SetIconDiskCacheDirectory(temp_.filePath(u"pixmapcache"_s));
  model_->ReloadSettings();
  QSignalSpy resets(model_.get(), &CollectionModel::modelReset);
  model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::Artist));
  ASSERT_TRUE(WaitFor([&resets]() { return resets.count() >= 2; }));

  Song first = MakeSong(1, u"A"_s, 1);
  first.set_art_embedded(true);
  Song second = MakeSong(2, u"A"_s, 2);
  const QString manual = temp_.filePath(u"manual.png"_s);
  const QString automatic = temp_.filePath(u"automatic.png"_s);
  QImage image(32, 32, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(manual));
  image.fill(Qt::blue);
  ASSERT_TRUE(image.save(automatic));
  second.set_art_manual(QUrl::fromLocalFile(manual));
  second.set_art_automatic(QUrl::fromLocalFile(automatic));
  model_->AddReAddOrUpdate({first, second});
  ASSERT_TRUE(WaitFor([this]() { return SongIndex(2).isValid(); }));

  QSignalSpy loaded(&*covers_, &AlbumCoverLoader::AlbumCoverLoaded);
  Select(1, false);
  EnterAlbum();
  ASSERT_EQ(2, CoverSongId());
  ASSERT_TRUE(WaitFor([&loaded]() { return !loaded.isEmpty(); }));
  EXPECT_EQ(AlbumCoverLoaderResult::Type::Manual, loaded.takeFirst().at(1).value<AlbumCoverLoaderResult>().type);

  // There are no album thumbnails to trigger a refresh through dataChanged.
  Settings().setValue(key, QStringList{u"art_automatic"_s, u"art_manual"_s});
  model_->ReloadSettings();
  ASSERT_TRUE(WaitFor([&loaded]() { return !loaded.isEmpty(); }));
  EXPECT_EQ(2, CoverSongId());
  EXPECT_EQ(AlbumCoverLoaderResult::Type::Automatic, loaded.takeFirst().at(1).value<AlbumCoverLoaderResult>().type);
}

TEST_F(AlbumModeControllerTest, ReplacingSelectedCoverAtSamePathCancelsOldLoadAndLeavesPlaybackAlone) {
  Song selected = MakeSong(3, u"B"_s, 1);
  selected.set_art_manual(QUrl::fromLocalFile(temp_.filePath(u"cover.jpg"_s)));
  model_->AddReAddOrUpdate({selected});
  ASSERT_TRUE(WaitFor([this, &selected]() { return model_->AlbumSongs(model_->IndexOfSong(3)).value(0).IsArtEqual(selected); }));

  Select(1);
  EnterAlbum();
  manager_->SetActiveToCurrent();
  const int playing = manager_->active_id();
  Select(3);
  const quint64 first = CoverRequest();
  ASSERT_NE(0, first);

  Q_EMIT backend_->AlbumArtChanged({MakeSong(1, u"A"_s, 1)});
  RefreshNow();
  EXPECT_EQ(first, CoverRequest());
  Q_EMIT backend_->AlbumArtChanged({selected});
  EXPECT_EQ(0, CoverRequest());
  RefreshNow();
  const quint64 second = CoverRequest();
  ASSERT_NE(0, second);
  ASSERT_NE(first, second);
  SendCover(first, Qt::red);
  EXPECT_EQ(second, CoverRequest());
  SendCover(second, Qt::blue);
  EXPECT_EQ(0, CoverRequest());
  EXPECT_EQ(playing, manager_->active_id());
  EXPECT_EQ(QList<int>({3}), SongIds(manager_->current()));

  container_->SetViewMode(PlaylistContainer::ViewMode::Playlists);
  Q_EMIT backend_->AlbumArtChanged({selected});
  RefreshNow();
  EXPECT_EQ(0, CoverRequest());
  EXPECT_EQ(regular_id_, manager_->current_id());
}

TEST_F(AlbumModeControllerTest, ReloadsTheTrackProvidingThePlayingSnapshotCover) {
  Song second = MakeSong(2, u"A"_s, 2);
  second.set_art_embedded(true);
  model_->AddReAddOrUpdate({second});
  ASSERT_TRUE(WaitFor([this]() { return model_->AlbumSongs(model_->IndexOfSong(2)).value(1).art_embedded(); }));
  Select(1);
  EnterAlbum();
  manager_->SetActiveToCurrent();
  const int playing = manager_->active_id();
  Select(3);
  manager_->SetCurrentPlaylist(playing);
  ASSERT_EQ(2, CoverSongId());
  const quint64 first = CoverRequest();
  ASSERT_NE(0, first);
  SendCover(first, Qt::red);

  // The first track has no art and the tree selection is still on album B.
  Q_EMIT backend_->AlbumArtChanged({MakeSong(3, u"B"_s, 1)});
  RefreshNow();
  EXPECT_EQ(0, CoverRequest());
  Q_EMIT backend_->AlbumArtChanged({second});
  RefreshNow();
  ASSERT_NE(0, CoverRequest());
  EXPECT_NE(first, CoverRequest());
  EXPECT_EQ(2, CoverSongId());
  EXPECT_EQ(playing, manager_->current_id());
  EXPECT_EQ(playing, manager_->active_id());

  // Removing this cover must drop the image from the snapshot too.
  const quint64 pending = CoverRequest();
  second.set_art_embedded(false);
  Q_EMIT backend_->AlbumArtChanged({second});
  Q_EMIT backend_->SongsChanged({second});
  ASSERT_TRUE(WaitFor([this]() { return CoverSongId() == 1; }));
  const quint64 fallback = CoverRequest();
  SendCover(pending, Qt::blue);
  EXPECT_EQ(fallback, CoverRequest());
  EXPECT_EQ(playing, manager_->current_id());
}

TEST_F(AlbumModeControllerTest, RestoringCollectionFocusKeepsTheShownPlayingSnapshot) {
  // MainWindow uses these connections to restore the selected collection item across both reload resets.
  QObject::connect(model_.get(), &CollectionModel::modelAboutToBeReset, tree_.get(), &CollectionTreeView::SaveFocus);
  QObject::connect(model_.get(), &CollectionModel::modelReset, tree_.get(), &CollectionTreeView::RestoreFocus);
  Select(1);
  EnterAlbum();
  manager_->SetActiveToCurrent();
  const int playing_album = manager_->active_id();
  Select(3, false);
  manager_->SetCurrentPlaylist(playing_album);
  ASSERT_EQ(QList<int>({1, 2}), SongIds(manager_->current()));

  QSignalSpy resets(model_.get(), &CollectionModel::modelReset);
  model_->Reset();
  ASSERT_TRUE(WaitFor([&resets]() { return resets.count() >= 2; }));
  model_->AddReAddOrUpdate({MakeSong(1, u"A"_s, 1), MakeSong(2, u"A"_s, 2), MakeSong(3, u"B"_s, 1)});
  ASSERT_TRUE(WaitFor([this]() { return SongIndex(3).isValid() && tree_->currentIndex() == SongIndex(3); }));
  RefreshNow();
  EXPECT_EQ(playing_album, manager_->current_id());
  EXPECT_EQ(QList<int>({1, 2}), SongIds(manager_->current()));

  // Actual keyboard-style navigation still resumes following the selected album.
  tree_->setCurrentIndex(SongIndex(3).parent());
  RefreshNow();
  EXPECT_EQ(QList<int>({3}), SongIds(manager_->current()));
  EXPECT_EQ(playing_album, manager_->active_id());
}

TEST_F(AlbumModeControllerTest, CollectionScopeChangeClearsPreviewWithoutStoppingPlayback) {
  Select(1);
  EnterAlbum();
  manager_->SetActiveToCurrent();
  const int active = manager_->active_id();
  model_->filter()->SetFilterDirectoryIds(QSet<int>());
  controller_->CollectionChanged();
  RefreshNow();
  EXPECT_EQ(0, manager_->current()->rowCount());
  EXPECT_EQ(active, manager_->active_id());
  EXPECT_EQ(QList<int>({1, 2}), SongIds(manager_->active()));
  EXPECT_EQ(0, CoverRequest());
}

TEST_F(AlbumModeControllerTest, AlbumSelectionRefreshesWhenAnotherBatchArrives) {
  Select(1);
  EnterAlbum();
  model_->AddReAddOrUpdate({MakeSong(4, u"A"_s, 3)});
  ASSERT_TRUE(WaitFor([this]() { return manager_->current()->rowCount() == 3; }));
  EXPECT_EQ(QList<int>({1, 2, 4}), SongIds(manager_->current()));
  EXPECT_EQ(regular_id_, manager_->active_id());
}

TEST_F(AlbumModeControllerTest, ContinuousCollectionUpdatesDoNotPostponeSelectedAlbum) {
  Select(1);
  EnterAlbum();
  ASSERT_EQ(QList<int>({1, 2}), SongIds(manager_->current()));

  // Collection batches arrive faster than the preview's refresh interval, as during an ongoing scan.
  // Keep them arriving until after the new selection appears, rather than allowing the preview to wait for a quiet period.
  const QModelIndex source = model_->IndexOfSong(1);
  int updates = 0;
  QTimer batches;
  batches.setInterval(1);
  QObject::connect(&batches, &QTimer::timeout, model_.get(), [this, source, &updates]() {
    ++updates;
    Q_EMIT model_->dataChanged(source, source);
  });
  batches.start();
  tree_->setCurrentIndex(SongIndex(3).parent());

  ASSERT_TRUE(QTest::qWaitFor([this]() { return SongIds(manager_->current()) == QList<int>({3}); }, 500));
  EXPECT_TRUE(batches.isActive());
  EXPECT_GT(updates, 1);
  EXPECT_EQ(regular_id_, manager_->active_id());
}

TEST_F(AlbumModeControllerTest, ReturningToAlbumModeResolvesTheCurrentlySelectedAlbum) {
  // Optional screenshots from the same real-container roundtrip. The isolated runner
  // points this at a workspace directory; ordinary tests do not show or capture it.
  const QString export_path = QString::fromLocal8Bit(qgetenv("JAGODA_TEST_SCREENSHOT_DIR"));
  std::unique_ptr<StyleSheetLoader> stylesheet;
  if (!export_path.isEmpty()) {
    ASSERT_TRUE(QDir().mkpath(export_path));
    stylesheet = make_unique<StyleSheetLoader>();
    stylesheet->SetStyleSheet(container_.get(), u":/style/strawberry.css"_s);
    container_->view()->SetReadOnlySettings(true);
    container_->view()->SetItemDelegates();
    container_->view()->ReloadSettings();
    container_->resize(900, 540);
    container_->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(container_.get()));
  }

  Select(1);
  EnterAlbum();
  if (!export_path.isEmpty()) {
    QImage cover(800, 800, QImage::Format_RGB32);
    QPainter painter(&cover);
    QLinearGradient gradient(0, 0, 800, 800);
    gradient.setColorAt(0.0, QColor(38, 45, 105));
    gradient.setColorAt(0.5, QColor(91, 74, 155));
    gradient.setColorAt(1.0, QColor(216, 140, 114));
    painter.fillRect(cover.rect(), gradient);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(240, 200, 140));
    painter.drawEllipse(QPointF(570, 220), 95, 95);
    painter.end();
    Q_EMIT covers_->AlbumCoverLoaded(CoverRequest(), AlbumCoverLoaderResult(true, AlbumCoverLoaderResult::Type::Manual, AlbumCoverImageResult(cover)));
    ASSERT_TRUE(WaitFor([this]() {
      const QTimeLine *fade = container_->view()->findChild<QTimeLine*>();
      return !fade || fade->state() == QTimeLine::NotRunning;
    }));
    QCoreApplication::processEvents();
    EXPECT_TRUE(container_->grab().save(QDir(export_path).filePath(u"header-album.png"_s)));
  }
  container_->SetViewMode(PlaylistContainer::ViewMode::Playlists);
  if (!export_path.isEmpty()) {
    QCoreApplication::processEvents();
    EXPECT_TRUE(container_->grab().save(QDir(export_path).filePath(u"header-playlists.png"_s)));
  }
  Select(3);
  EXPECT_EQ(regular_id_, manager_->current_id());
  EnterAlbum();
  EXPECT_EQ(QList<int>({3}), SongIds(manager_->current()));
}
