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

#include "gtest_include.h"

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QHeaderView>
#include <QKeyEvent>
#include <QModelIndex>
#include <QMouseEvent>
#include <QWidget>
#include <QColor>
#include <QDir>
#include <QFont>
#include <QPalette>
#include <QPainter>
#include <QPolygon>
#include <QScopeGuard>
#include <QImage>
#include <QMetaObject>
#include <QString>
#include <QTest>
#include <QTimeLine>
#include <QUrl>
#include <QItemSelectionModel>
#include <QTemporaryDir>
#include <QItemSelection>
#include <QStringList>
#include <QUndoStack>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QSignalSpy>
#include <memory>

#include "core/memorydatabase.h"
#include "core/settings.h"
#include "core/song.h"
#include "core/stylesheetloader.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "constants/appearancesettings.h"
#include "constants/playlistsettings.h"
#include "covermanager/albumcoverimageresult.h"
#include "covermanager/albumcoverloaderresult.h"
#include "playlist/playlist.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlistheader.h"
#include "playlist/playlistview.h"
#include "playlist/playlistdelegates.h"
#include "widgets/ratingpainter.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class StructuralEditTestView : public PlaylistView {
 public:
  using PlaylistView::dragEnterEvent;
  using PlaylistView::dragMoveEvent;
  using PlaylistView::dropEvent;
};

class PlaylistViewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The album cover fills the whole playlist, without opacity or blur, so the color of the cover is the color in the middle of the playlist.
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(AppearanceSettings::BackgroundImageType::Album));
    s.setValue(AppearanceSettings::kBackgroundImageStretch, true);
    s.setValue(AppearanceSettings::kBackgroundImageKeepAspectRatio, false);
    s.setValue(AppearanceSettings::kBackgroundImageBlurRadius, 0);
    s.setValue(AppearanceSettings::kBackgroundImageOpacityLevel, 100);
    s.endGroup();
  }

  void TearDown() override {
    Settings().remove(QLatin1String(AppearanceSettings::kSettingsGroup));
    Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));
  }

  // The view needs a playlist when it's shown.
  // The header is hidden, since the rating delegate is only created by Init(), and the header uses it when the mouse enters.
  static void ShowView(Playlist *playlist, PlaylistView *view) {
    view->setModel(playlist->filter());
    view->SetPlaylist(playlist);
    view->setHeaderHidden(true);
    view->ReloadSettings();
    view->resize(300, 300);
    if (view->parentWidget()) view->parentWidget()->show();
    view->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(view));
  }

  // Waits until the previous background image has faded out, without painting, since the fading is not painted while the window is minimized.
  static bool WaitForFade(PlaylistView *view) {
    const QTimeLine *fade_animation = view->findChild<QTimeLine*>();
    return fade_animation && QTest::qWaitFor([fade_animation]() { return fade_animation->state() == QTimeLine::State::NotRunning; }, 5000);
  }

  static Song MakeSong(const QString &album) {
    Song song;
    song.Init(u"Title"_s, u"Artist"_s, album, 123);
    // Songs are compared by the URL, a song without one is the same as no song.
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + album + u".flac"_s));
    return song;
  }

  static void Play(PlaylistView *view, const Song &song, const QColor &color) {
    QMetaObject::invokeMethod(view, "SongChanged", Qt::DirectConnection, Q_ARG(Song, song));
    DeliverCover(view, song, color);
  }

  static void DeliverCover(PlaylistView *view, const Song &song, const QColor &color, const AlbumCoverLoaderResult::Type type = AlbumCoverLoaderResult::Type::Manual) {
    QImage image(100, 100, QImage::Format_ARGB32);
    image.fill(color);
    AlbumCoverImageResult album_cover;
    album_cover.image = image;
    const AlbumCoverLoaderResult result(true, type, album_cover);
    QMetaObject::invokeMethod(view, "AlbumCoverLoaded", Qt::DirectConnection, Q_ARG(Song, song), Q_ARG(AlbumCoverLoaderResult, result));
  }

  static QImage RenderedViewport(PlaylistView *view) {
    // QAbstractScrollArea paints its stylesheet background behind the viewport.
    // Grabbing that child alone omits it, including on a plain QTreeView. Render
    // the window, then crop exactly to the viewport so borders cannot count as
    // image detail and coordinates remain relative to the song rows.
    QWidget *window = view->window();
    const QImage rendered = window->grab().toImage();
    const qreal ratio = rendered.devicePixelRatio();
    const QPoint origin = view->viewport()->mapTo(window, QPoint());
    QImage image = rendered.copy(QRect(qRound(origin.x() * ratio), qRound(origin.y() * ratio),
                                      qRound(view->viewport()->width() * ratio), qRound(view->viewport()->height() * ratio)));
    image.setDevicePixelRatio(ratio);
    return image;
  }

  static QColor BackgroundColor(PlaylistView *view) {
    const QImage image = RenderedViewport(view);
    return image.pixelColor(image.width() / 2, image.height() / 2);
  }

  static void ApplyPlaylistStyle(QWidget *window, PlaylistView *view, StyleSheetLoader *loader) {
    loader->SetStyleSheet(window, u":/style/strawberry.css"_s);
    QObject::connect(view, &PlaylistView::BackgroundPropertyChanged, window, [window]() {
      // Match MainWindow::RefreshStyleSheet when a dynamic background property
      // changes, including its clear-and-reapply sequence.
      const QString stylesheet = window->styleSheet();
      window->setStyleSheet(QString());
      window->setStyleSheet(stylesheet);
    });
  }

  static bool HasImageDetail(const QImage &image) {
    if (image.isNull()) return false;
    const QRgb first_pixel = image.pixel(0, 0);
    for (int y = 0; y < image.height(); ++y) {
      for (int x = 0; x < image.width(); ++x) {
        if (image.pixel(x, y) != first_pixel) return true;
      }
    }
    return false;
  }

  static void SetRowDensity(const AppearanceSettings::RowDensity row_density) {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kRowDensity, static_cast<int>(row_density));
    s.endGroup();
  }

  static bool IsRed(const QColor &color) { return color.red() > color.green() + 100; }
  static bool IsGreen(const QColor &color) { return color.green() > color.red() + 100; }
  static bool IsBlue(const QColor &color) { return color.blue() > color.red() + 100; }

  static QImage SolidImage(const QColor &color) {
    QImage image(600, 600, QImage::Format_ARGB32);
    image.fill(color);
    return image;
  }

  // A song which can be edited in the playlist, and a CUE track, which can't be edited.
  static Song MakeEditableSong(const QString &title) {
    Song song(Song::Source::LocalFile);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + title + u".flac"_s));
    song.set_filetype(Song::FileType::FLAC);
    return song;
  }

  static Song MakeCueSong(const QString &title) {
    Song song = MakeEditableSong(title);
    song.set_cue_path(u"/music/"_s + title + u".cue"_s);
    return song;
  }

  // Only the title, artist and length columns are shown, the length can't be edited.
  static void ShowOnlyTitleArtistAndLength(PlaylistView *view) {
    QHeaderView *header = view->header();
    for (int column = 0; column < header->count(); ++column) {
      const Playlist::Column playlist_column = static_cast<Playlist::Column>(column);
      header->setSectionHidden(column, playlist_column != Playlist::Column::Title && playlist_column != Playlist::Column::Artist && playlist_column != Playlist::Column::Length);
    }
  }

  // Starts editing the cell, and returns the editor.
  static QWidget *Edit(PlaylistView *view, const QModelIndex &idx) {
    view->setCurrentIndex(idx);
    view->edit(idx);
    return view->indexWidget(idx);
  }

  // The current cell is edited when it has an editor, the editor is removed when editing ends.
  static bool IsEditing(PlaylistView *view) {
    return view->indexWidget(view->currentIndex()) != nullptr;
  }
};

TEST_F(PlaylistViewTest, HeaderMenuOnlyHasLockRatingForRatingColumn) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ASSERT_NO_FATAL_FAILURE(ShowView(&playlist, &view));

  PlaylistHeader *header = view.findChild<PlaylistHeader*>();
  ASSERT_NE(nullptr, header);
  const int title = static_cast<int>(Playlist::Column::Title);
  const int rating = static_cast<int>(Playlist::Column::Rating);
  header->SetStretchEnabled(false);
  for (int i = 0; i < header->count(); ++i) {
    header->setSectionHidden(i, i != title && i != rating);
  }
  header->resizeSection(title, 90);
  header->resizeSection(rating, 90);

  const auto has_lock_rating = [header](const int x) {
    const QPoint pos(x, 1);
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, header->viewport()->mapToGlobal(pos));
    header->contextMenuEvent(&event);
    QWidget *menu = QApplication::activePopupWidget();
    EXPECT_NE(nullptr, menu);
    if (!menu) return false;
    bool visible = false;
    const QList<QAction*> actions = menu->actions();
    for (const QAction *action : actions) {
      if (action->text() == PlaylistHeader::tr("&Lock rating")) visible = action->isVisible();
    }
    menu->close();
    return visible;
  };
  const auto column_x = [header](const int column) { return header->sectionViewportPosition(column) + header->sectionSize(column) / 2; };
  const int outside = header->length() + 10;
  ASSERT_EQ(-1, header->logicalIndexAt(outside));

  // Check the empty area both initially and after the action was visible.
  EXPECT_FALSE(has_lock_rating(outside));
  EXPECT_TRUE(has_lock_rating(column_x(rating)));
  EXPECT_FALSE(has_lock_rating(outside));
  EXPECT_FALSE(has_lock_rating(column_x(title)));

}

class PlaylistRatingTest : public PlaylistViewTest, public ::testing::WithParamInterface<bool> {
 protected:
  void SetUp() override {
    PlaylistViewTest::SetUp();
    backend_->Init(std::make_shared<MemoryDatabase>(nullptr), nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    ASSERT_TRUE(directory_.isValid());
    backend_->AddDirectory(directory_.path());
    const CollectionDirectoryList directories = backend_->GetAllDirectories();
    ASSERT_EQ(1, directories.count());
    SongList songs;
    for (const QString &title : {u"Hidden"_s, u"Track one"_s, u"Track two"_s, u"Track three"_s}) {
      Song song = MakeEditableSong(title);
      song.set_source(Song::Source::Collection);
      song.set_directory_id(directories.first().id);
      song.set_url(QUrl::fromLocalFile(directory_.filePath(title + u".flac"_s)));
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_filesize(1);
      backend_->AddOrUpdateSongs({song});
      const SongList saved = backend_->GetSongsByUrl(song.url());
      ASSERT_EQ(1, saved.size());
      songs << saved.first();
      ids_ << saved.first().id();
    }
    playlist_.InsertCollectionItems(songs);
    playlist_.InsertSongs({MakeEditableSong(u"Track outside the collection"_s)});
    playlist_.filter()->SetFilterString(u"title:Track"_s);
    ASSERT_EQ(4, playlist_.filter()->rowCount());

    view_.SetItemDelegates();
    ASSERT_NO_FATAL_FAILURE(ShowView(&playlist_, &view_));
    view_.SetStructuralEditingEnabled(GetParam());
    view_.setSelectionMode(QAbstractItemView::ExtendedSelection);
    view_.header()->setSectionHidden(kRating, false);
    view_.header()->moveSection(view_.header()->visualIndex(kRating), 0);
    view_.header()->resizeSection(kRating, 100);
    ASSERT_TRUE(Rating(0).data(Playlist::Role_CanSetRating).toBool());
    ASSERT_FALSE(Rating(3).data(Playlist::Role_CanSetRating).toBool());
  }

  QModelIndex Rating(int row) const { return view_.model()->index(row, kRating); }

  void Click(int row, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    const QPoint pos = view_.visualRect(Rating(row)).center();
    ASSERT_EQ(Rating(row), view_.indexAt(pos));
    QTest::mouseClick(view_.viewport(), Qt::LeftButton, modifiers, pos);
    // Rating writes are queued on the backend, which lives on this thread.
    QCoreApplication::sendPostedEvents(backend_.get(), QEvent::MetaCall);
  }

  QList<float> Ratings() const {
    QList<float> ratings;
    for (const int id : ids_) ratings << backend_->GetSongById(id).rating();
    return ratings;
  }

  static constexpr int kRating = static_cast<int>(Playlist::Column::Rating);
  QTemporaryDir directory_;
  QList<int> ids_;
  const std::shared_ptr<CollectionBackend> backend_ = std::make_shared<CollectionBackend>();
  Playlist playlist_{nullptr, nullptr, nullptr, backend_, nullptr, 1};
  PlaylistView view_;
};

TEST_P(PlaylistRatingTest, SelectionModifiersClearPreviewAndDoNotRateSongs) {
  auto *delegate = qobject_cast<RatingItemDelegate*>(view_.itemDelegateForColumn(kRating));
  ASSERT_NE(nullptr, delegate);
  const auto hover = [this](Qt::KeyboardModifiers modifiers) {
    const QPointF pos = view_.visualRect(Rating(1)).center();
    QMouseEvent move(QEvent::MouseMove, pos, view_.viewport()->mapToGlobal(pos), Qt::NoButton, Qt::NoButton, modifiers);
    QCoreApplication::sendEvent(view_.viewport(), &move);
  };
  const struct {
    Qt::Key key;
    Qt::KeyboardModifier modifier;
  } cases[] = {
    {Qt::Key_Control, Qt::ControlModifier},
    {Qt::Key_Shift, Qt::ShiftModifier},
#ifdef Q_OS_MACOS
    // Qt maps Command to ControlModifier and physical Control to MetaModifier.
    {Qt::Key_Meta, Qt::MetaModifier},
#endif
  };
  const QList<float> before = Ratings();
  QSignalSpy changes(backend_.get(), &CollectionBackend::SongsRatingChanged);
  for (const auto &input : cases) {
    SCOPED_TRACE(static_cast<int>(input.key));
    view_.setCurrentIndex(Rating(0));
    view_.selectAll();
    hover(input.modifier);
    EXPECT_FALSE(delegate->is_mouse_over());
    hover(Qt::NoModifier);
    ASSERT_EQ(Rating(1), delegate->mouse_over_index());
    QKeyEvent press(QEvent::KeyPress, input.key, input.modifier);
    QCoreApplication::sendEvent(&view_, &press);
    EXPECT_FALSE(delegate->is_mouse_over());

    // A different widget might have received the modifier key press.
    hover(Qt::NoModifier);
    ASSERT_TRUE(delegate->is_mouse_over());
    Click(1, input.modifier);
    EXPECT_FALSE(delegate->is_mouse_over());
    EXPECT_TRUE(changes.isEmpty());
    EXPECT_EQ(before, Ratings());
    if (input.modifier == Qt::ControlModifier) {
      EXPECT_FALSE(view_.selectionModel()->isSelected(Rating(1)));
      EXPECT_TRUE(view_.selectionModel()->isSelected(Rating(0)));
    }
  }
}

TEST_P(PlaylistRatingTest, RatesOnlySelectedCollectionRowsThroughFilter) {
  const QList<float> before = Ratings();
  QSignalSpy changes(backend_.get(), &CollectionBackend::SongsRatingChanged);
  view_.clearSelection();
  for (const int row : {0, 2, 3}) {
    view_.selectionModel()->select(Rating(row), QItemSelectionModel::Select | QItemSelectionModel::Rows);
  }
  Click(2);
  EXPECT_EQ(1, changes.count());
  EXPECT_EQ(QList<float>({before[0], 0.5F, before[2], 0.5F}), Ratings());

  // An unselected rating affects just that song.
  view_.selectionModel()->select(Rating(0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  Click(1);
  EXPECT_EQ(2, changes.count());
  EXPECT_EQ(QList<float>({before[0], 0.5F, 0.5F, 0.5F}), Ratings());
  Click(3);
  EXPECT_EQ(2, changes.count());
}

TEST_P(PlaylistRatingTest, NarrowColumnRatesTheVisibleStars) {
  const QList<float> before = Ratings();
  auto *header = qobject_cast<PlaylistHeader*>(view_.header());
  ASSERT_NE(nullptr, header);
  header->SetStretchEnabled(false);
  constexpr int width = RatingPainter::kStarSize * RatingPainter::kStarCount / 2;
  header->resizeSection(kRating, width);
  view_.selectAll();
  const QRect cell = view_.visualRect(Rating(1));
  ASSERT_EQ(width, cell.width());
  // Only the left part of the star strip fits. The middle of the first
  // visible star must still give half a star to every selected track.
  const QPoint pos(cell.left() + RatingPainter::kStarSize / 2, cell.center().y());
  ASSERT_EQ(Rating(1), view_.indexAt(pos));
  QTest::mouseClick(view_.viewport(), Qt::LeftButton, Qt::NoModifier, pos);
  QCoreApplication::sendPostedEvents(backend_.get(), QEvent::MetaCall);
  EXPECT_EQ(QList<float>({before[0], 0.1F, 0.1F, 0.1F}), Ratings());
}

INSTANTIATE_TEST_SUITE_P(AlbumAndPlaylist, PlaylistRatingTest, ::testing::Bool());

TEST_F(PlaylistViewTest, AlbumPreviewRejectsDeleteButKeepsPlaybackAndMetadataEditing) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeEditableSong(u"First"_s) << MakeEditableSong(u"Second"_s));
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);
  const QModelIndex title = playlist.filter()->index(0, static_cast<int>(Playlist::Column::Title));
  view.setCurrentIndex(title);
  view.selectionModel()->select(title, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  view.SetStructuralEditingEnabled(false);
  const int undo_count = playlist.undo_stack()->count();

  view.RemoveSelected();
  QTest::keyClick(&view, Qt::Key_Delete);
#ifdef Q_OS_MACOS
  QTest::keyClick(&view, Qt::Key_Backspace);
#endif
  EXPECT_EQ(2, playlist.rowCount());
  EXPECT_EQ(undo_count, playlist.undo_stack()->count());
  QSignalSpy play(&view, &PlaylistView::PlayItem);
  QTest::keyClick(&view, Qt::Key_Return);
  ASSERT_EQ(1, play.count());
  EXPECT_EQ(title, qvariant_cast<QModelIndex>(play.first().first()));
  QWidget *editor = Edit(&view, title);
  ASSERT_NE(nullptr, editor);
  QTest::keyClick(editor, Qt::Key_Escape);

  view.SetStructuralEditingEnabled(true);
  view.RemoveSelected();
  EXPECT_EQ(1, playlist.rowCount());

}

TEST_F(PlaylistViewTest, AlbumPreviewRejectsDirectDropsAndRestoresNormalDragAndSortControls) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeEditableSong(u"First"_s) << MakeEditableSong(u"Second"_s));
  StructuralEditTestView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  view.setDragDropMode(QAbstractItemView::DragDrop);
  view.header()->setSectionsClickable(true);
  view.SetStructuralEditingEnabled(false);
  EXPECT_EQ(QAbstractItemView::DragOnly, view.dragDropMode());
  EXPECT_TRUE(view.dragEnabled());
  EXPECT_FALSE(view.acceptDrops());
  EXPECT_FALSE(view.header()->sectionsClickable());
  std::unique_ptr<QMimeData> data(playlist.mimeData({playlist.index(0, 0)}));
  for (const Qt::DropAction action : {Qt::CopyAction, Qt::MoveAction}) {
    QDragEnterEvent enter(QPoint(20, 20), action, data.get(), Qt::LeftButton, Qt::NoModifier);
    view.dragEnterEvent(&enter);
    EXPECT_FALSE(enter.isAccepted());
    QDragMoveEvent move(QPoint(20, 20), action, data.get(), Qt::LeftButton, Qt::NoModifier);
    view.dragMoveEvent(&move);
    EXPECT_FALSE(move.isAccepted());
    QDropEvent drop(QPointF(20, 20), action, data.get(), Qt::LeftButton, Qt::NoModifier);
    view.dropEvent(&drop);
    EXPECT_FALSE(drop.isAccepted());
  }
  ASSERT_EQ(2, playlist.rowCount());
  EXPECT_EQ(u"First"_s, playlist.GetAllSongs().at(0).title());
  EXPECT_EQ(u"Second"_s, playlist.GetAllSongs().at(1).title());

  // Refreshing another album must not replace the saved normal configuration with the restricted one.
  view.SetStructuralEditingEnabled(false);
  view.SetStructuralEditingEnabled(true);
  EXPECT_EQ(QAbstractItemView::DragDrop, view.dragDropMode());
  EXPECT_TRUE(view.acceptDrops());
  EXPECT_TRUE(view.header()->sectionsClickable());

}

// Regression test: when playback was stopped while the window was minimized, the cover of the album played before was shown before the cover of the next album, since the scaled cover is only updated when it's painted.
TEST_F(PlaylistViewTest, StoppedWhileMinimizedDoesNotFadeFromPreviousCover) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  Play(&view, MakeSong(u"First album"_s), Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  // Nothing is painted while the window is minimized, it's still visible.
  view.setUpdatesEnabled(false);
  QMetaObject::invokeMethod(&view, "Stopped", Qt::DirectConnection);
  ASSERT_TRUE(WaitForFade(&view));
  view.setUpdatesEnabled(true);
  EXPECT_FALSE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  // The fading starts with only the previous cover, which is none.
  Play(&view, MakeSong(u"Second album"_s), Qt::green);
  EXPECT_FALSE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsGreen(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

}

// The cover fades from the cover of the album played before.
TEST_F(PlaylistViewTest, NewCoverFadesFromPreviousCover) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  Play(&view, MakeSong(u"First album"_s), Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsRed(BackgroundColor(&view)));

  Play(&view, MakeSong(u"Second album"_s), Qt::green);
  EXPECT_TRUE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsGreen(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

}

// The rows are at least as high as the row density from the settings, and get the new height when it's changed.
TEST_F(PlaylistViewTest, RowDensitySetsTheRowHeight) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"Album"_s));

  PlaylistView view;
  // The delegates for the columns are created by Init(), which needs the application.
  view.setItemDelegate(new PlaylistDelegateBase(&view));
  SetRowDensity(AppearanceSettings::RowDensity::Compact);
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const QModelIndex idx = playlist.filter()->index(0, 0);
  const int compact_height = view.visualRect(idx).height();
  EXPECT_GE(compact_height, AppearanceSettings::RowHeight(AppearanceSettings::RowDensity::Compact));

  SetRowDensity(AppearanceSettings::RowDensity::Comfortable);
  view.ReloadSettings();
  constexpr int comfortable_height = AppearanceSettings::RowHeight(AppearanceSettings::RowDensity::Comfortable);
  EXPECT_TRUE(QTest::qWaitFor([&view, &idx]() { return view.visualRect(idx).height() >= comfortable_height; }, 5000)) << view.visualRect(idx).height();
  EXPECT_GE(view.visualRect(idx).height(), compact_height);

}

// A cover set again before the cover set before was painted keeps fading out the cover which is shown.
TEST_F(PlaylistViewTest, CoverChangedAgainBeforePaintKeepsFadingFromShownCover) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  Play(&view, MakeSong(u"First album"_s), Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsRed(BackgroundColor(&view)));

  Play(&view, MakeSong(u"Second album"_s), Qt::green);
  Play(&view, MakeSong(u"Third album"_s), Qt::blue);
  EXPECT_TRUE(IsRed(BackgroundColor(&view))) << BackgroundColor(&view).name().toStdString();

  ASSERT_TRUE(WaitForFade(&view));
  const QColor color = BackgroundColor(&view);
  EXPECT_GT(color.blue(), color.red() + 100) << color.name().toStdString();

}

TEST_F(PlaylistViewTest, CustomBackgroundReturnsWhenPlaybackStopsOrCoverIsMissing) {

  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  QImage fallback(32, 32, QImage::Format_ARGB32);
  fallback.fill(Qt::green);
  const QString filename = directory.filePath(u"background.png"_s);
  ASSERT_TRUE(fallback.save(filename));
  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(AppearanceSettings::BackgroundImageType::Custom));
    s.setValue(AppearanceSettings::kBackgroundImageFilename, filename);
    s.setValue(AppearanceSettings::kBackgroundImageAlbumCoverWhenPlaying, true);
  }

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsGreen(BackgroundColor(&view)));

  const Song first = MakeSong(u"First album"_s);
  Play(&view, first, Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsRed(BackgroundColor(&view)));
  // Paused is connected to StopGlowing; it must keep the artwork.
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "StopGlowing", Qt::DirectConnection));
  EXPECT_TRUE(IsRed(BackgroundColor(&view)));

  const Song second = MakeSong(u"Without a cover"_s);
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "SongChanged", Qt::DirectConnection, Q_ARG(Song, second)));
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsGreen(BackgroundColor(&view)));
  // Neither a late result nor the loader's default placeholder is current album artwork.
  DeliverCover(&view, first, Qt::blue);
  DeliverCover(&view, second, Qt::blue, AlbumCoverLoaderResult::Type::None);
  EXPECT_TRUE(IsGreen(BackgroundColor(&view)));
  // A settings reload must not turn a cached placeholder into an album cover.
  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImagePosition, static_cast<int>(AppearanceSettings::BackgroundImagePosition::Middle));
  }
  view.ReloadSettings();
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsGreen(BackgroundColor(&view)));

  DeliverCover(&view, second, Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsRed(BackgroundColor(&view)));
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "Stopped", Qt::DirectConnection));
  ASSERT_TRUE(WaitForFade(&view));
  DeliverCover(&view, second, Qt::blue);
  EXPECT_TRUE(IsGreen(BackgroundColor(&view)));

}

TEST_F(PlaylistViewTest, AlbumBackgroundWorksWhenConfiguredBackgroundIsDisabled) {

  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(AppearanceSettings::BackgroundImageType::None));
    s.setValue(AppearanceSettings::kBackgroundImageStretch, false);
    s.remove(AppearanceSettings::kBackgroundImageMaxSize);
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(WaitForFade(&view));
  const QImage empty_background = view.viewport()->grab().toImage();

  // The image must render even when normal backgrounds are disabled and their size was never configured.
  view.SetAlbumBackground(SolidImage(Qt::red));
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsRed(BackgroundColor(&view)));
  EXPECT_EQ(AppearanceSettings::BackgroundImageType::None, view.background_image_type());

  // A new selection with missing/loading artwork clears the old image immediately, including its fade cache.
  view.SetAlbumBackground(QImage());
  EXPECT_EQ(empty_background, view.viewport()->grab().toImage());
  Play(&view, MakeSong(u"Playing elsewhere"_s), Qt::green);
  EXPECT_EQ(empty_background, view.viewport()->grab().toImage());
  view.ClearAlbumBackground();
  EXPECT_EQ(empty_background, view.viewport()->grab().toImage());

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  EXPECT_EQ(static_cast<int>(AppearanceSettings::BackgroundImageType::None), s.value(AppearanceSettings::kBackgroundImageType).toInt());
  EXPECT_FALSE(s.contains(AppearanceSettings::kBackgroundImageMaxSize));

}

TEST_F(PlaylistViewTest, AlbumBackgroundPreservesTheLatestPlaybackArtwork) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(WaitForFade(&view));
  const QImage empty_background = view.viewport()->grab().toImage();
  const Song first = MakeSong(u"First playing album"_s);
  const Song second = MakeSong(u"Second playing album"_s);
  Play(&view, first, Qt::red);
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsRed(BackgroundColor(&view)));

  view.SetAlbumBackground(SolidImage(Qt::green));
  EXPECT_FALSE(IsRed(BackgroundColor(&view)));
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsGreen(BackgroundColor(&view)));
  Play(&view, second, Qt::blue);
  DeliverCover(&view, first, Qt::red);
  EXPECT_TRUE(IsGreen(BackgroundColor(&view)));
  // Playback updates cache their cover without restarting the selected album's fade.
  ASSERT_NE(nullptr, view.findChild<QTimeLine*>());
  EXPECT_EQ(QTimeLine::State::NotRunning, view.findChild<QTimeLine*>()->state());

  view.ClearAlbumBackground();
  EXPECT_FALSE(IsGreen(BackgroundColor(&view)));
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsBlue(BackgroundColor(&view)));

  view.SetAlbumBackground(SolidImage(Qt::green));
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "Stopped", Qt::DirectConnection));
  DeliverCover(&view, second, Qt::blue);
  EXPECT_TRUE(IsGreen(BackgroundColor(&view)));
  view.ClearAlbumBackground();
  EXPECT_EQ(empty_background, view.viewport()->grab().toImage());

}

TEST_F(PlaylistViewTest, AlbumBackgroundSurvivesSettingsChangesAndRestoresCustomImage) {

  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const QString first_filename = directory.filePath(u"first.png"_s);
  const QString second_filename = directory.filePath(u"second.png"_s);
  ASSERT_TRUE(SolidImage(Qt::green).save(first_filename));
  ASSERT_TRUE(SolidImage(Qt::blue).save(second_filename));
  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(AppearanceSettings::BackgroundImageType::Custom));
    s.setValue(AppearanceSettings::kBackgroundImageFilename, first_filename);
    s.setValue(AppearanceSettings::kBackgroundImageAlbumCoverWhenPlaying, false);
  }
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsGreen(BackgroundColor(&view)));

  view.SetAlbumBackground(SolidImage(Qt::red));
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(IsRed(BackgroundColor(&view)));
  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageFilename, second_filename);
    s.setValue(AppearanceSettings::kBackgroundImageOpacityLevel, 0);
  }
  view.ReloadSettings();
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_FALSE(IsRed(BackgroundColor(&view)));
  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageOpacityLevel, 100);
  }
  view.ReloadSettings();
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsRed(BackgroundColor(&view)));
  view.ClearAlbumBackground();
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsBlue(BackgroundColor(&view)));

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  EXPECT_EQ(static_cast<int>(AppearanceSettings::BackgroundImageType::Custom), s.value(AppearanceSettings::kBackgroundImageType).toInt());
  EXPECT_EQ(second_filename, s.value(AppearanceSettings::kBackgroundImageFilename).toString());
  EXPECT_FALSE(s.value(AppearanceSettings::kBackgroundImageAlbumCoverWhenPlaying).toBool());

}

class PlaylistViewBuiltInBackgroundTest : public PlaylistViewTest, public ::testing::WithParamInterface<AppearanceSettings::BackgroundImageType> {};

// Use the real stylesheet, including the built-in picture, so switching artwork cannot leave it underneath the cover or lose it on stop.
TEST_P(PlaylistViewBuiltInBackgroundTest, BuiltInImageReturnsAfterArtworkAndMissingCover) {

  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(GetParam()));
    s.setValue(AppearanceSettings::kBackgroundImageAlbumCoverWhenPlaying, false);
  }
  QWidget window;
  window.resize(300, 300);
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view(&window);
  view.setObjectName(u"playlist"_s);
  StyleSheetLoader loader;
  ApplyPlaylistStyle(&window, &view, &loader);
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(WaitForFade(&view));
  const QImage fallback = RenderedViewport(&view);
  ASSERT_TRUE(HasImageDetail(fallback)) << "The built-in image must be visible before testing restoration";

  const Song song = MakeSong(u"Album"_s);
  Play(&view, song, Qt::red);
  EXPECT_EQ(fallback, RenderedViewport(&view));
  // Enabling the option during playback uses the current cover without waiting for the next song.
  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageAlbumCoverWhenPlaying, true);
  }
  view.ReloadSettings();
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsRed(BackgroundColor(&view)));
  EXPECT_NE(fallback, RenderedViewport(&view));
  EXPECT_FALSE(view.property("default_background_enabled").toBool());
  EXPECT_FALSE(view.property("strawbs_background_enabled").toBool());

  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "Stopped", Qt::DirectConnection));
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_EQ(fallback, RenderedViewport(&view));
  const Song missing_cover = MakeSong(u"Without artwork"_s);
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "SongChanged", Qt::DirectConnection, Q_ARG(Song, missing_cover)));
  DeliverCover(&view, missing_cover, Qt::blue, AlbumCoverLoaderResult::Type::Unset);
  EXPECT_EQ(fallback, RenderedViewport(&view));

}

TEST_P(PlaylistViewBuiltInBackgroundTest, AlbumBackgroundSuppressesAndRestoresBuiltInImage) {

  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, static_cast<int>(GetParam()));
    s.setValue(AppearanceSettings::kBackgroundImageAlbumCoverWhenPlaying, false);
  }
  QWidget window;
  window.resize(300, 300);
  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  PlaylistView view(&window);
  view.setObjectName(u"playlist"_s);
  StyleSheetLoader loader;
  ApplyPlaylistStyle(&window, &view, &loader);
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(WaitForFade(&view));
  const QImage fallback = RenderedViewport(&view);
  ASSERT_TRUE(HasImageDetail(fallback)) << "The built-in image must be visible before testing suppression";

  view.SetAlbumBackground(QImage());
  EXPECT_FALSE(view.property("default_background_enabled").toBool());
  EXPECT_FALSE(view.property("strawbs_background_enabled").toBool());
  const QImage empty_background = RenderedViewport(&view);
  EXPECT_NE(fallback, empty_background);
  view.SetAlbumBackground(SolidImage(Qt::red));
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsRed(BackgroundColor(&view)));
  view.SetAlbumBackground(QImage());
  EXPECT_EQ(empty_background, RenderedViewport(&view));
  view.ClearAlbumBackground();
  EXPECT_EQ(fallback, RenderedViewport(&view));
  EXPECT_EQ(GetParam(), view.background_image_type());

}

INSTANTIATE_TEST_SUITE_P(DefaultAndBlueberries, PlaylistViewBuiltInBackgroundTest,
                        ::testing::Values(AppearanceSettings::BackgroundImageType::Default, AppearanceSettings::BackgroundImageType::Strawbs));

class PlaylistViewDefaultAlbumBackgroundTest : public PlaylistViewTest, public ::testing::WithParamInterface<bool> {};

TEST_P(PlaylistViewDefaultAlbumBackgroundTest, SelectedArtworkIsVisibleWithDefaultSettingsAndRows) {

  // Unlike the other background tests, use the actual defaults: 40% opacity,
  // no blur or stretch, bottom-right placement, and alternating song rows.
  Settings().remove(QLatin1String(AppearanceSettings::kSettingsGroup));
  Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));
  const QPalette original_palette = QApplication::palette();
  const auto restore_palette = qScopeGuard([original_palette]() { QApplication::setPalette(original_palette); });
  const bool dark = GetParam();
  const QColor base = dark ? QColor(24, 26, 30) : QColor(Qt::white);
  QPalette palette = original_palette;
  palette.setColor(QPalette::Base, base);
  palette.setColor(QPalette::Window, base);
  palette.setColor(QPalette::Text, dark ? Qt::white : Qt::black);
  palette.setColor(QPalette::WindowText, dark ? Qt::white : Qt::black);
  palette.setColor(QPalette::AlternateBase, dark ? QColor(42, 45, 50) : QColor(245, 245, 245));
  // Appearance::SetCustomPaletteColors changes the application palette. The
  // playlist's proxy style also reads it; a window-only palette is not a theme.
  QApplication::setPalette(palette);
  QWidget window;

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  const QStringList titles{u"First light"_s, u"Along the coast"_s, u"Open water"_s,
                          u"A distant shore"_s, u"Evening colours"_s, u"Home again"_s};
  for (int i = 0; i < titles.count(); ++i) {
    Song song = MakeEditableSong(titles[i]);
    song.set_artist(u"The Test Ensemble"_s);
    song.set_album(u"Field Notes"_s);
    song.set_track(i + 1);
    songs << song;
  }
  playlist.InsertSongs(songs);
  PlaylistView view(&window);
  view.setObjectName(u"playlist"_s);
  view.setItemDelegate(new PlaylistDelegateBase(&view));
  StyleSheetLoader loader;
  ApplyPlaylistStyle(&window, &view, &loader);
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);
  window.resize(720, 480);
  view.resize(window.size());
  view.setColumnWidth(static_cast<int>(Playlist::Column::Title), 310);
  view.setColumnWidth(static_cast<int>(Playlist::Column::Artist), 240);
  view.selectionModel()->clear();
  ASSERT_TRUE(WaitForFade(&view));
  ASSERT_TRUE(view.alternatingRowColors());
  const QImage playlists = RenderedViewport(&view);

  // The lower strip is a flat color for an exact blend check; the rest is a
  // recognizable synthetic cover for optional, reproducible visual inspection.
  const QColor cover_sample(220, 80, 40);
  QImage artwork(600, 600, QImage::Format_ARGB32);
  artwork.fill(QColor(24, 58, 85));
  {
    QPainter painter(&artwork);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(245, 190, 68));
    painter.drawEllipse(QPoint(435, 175), 95, 95);
    painter.setBrush(QColor(44, 120, 105));
    painter.drawPolygon(QPolygon{QPoint(0, 420), QPoint(230, 270), QPoint(430, 425), QPoint(600, 330), QPoint(600, 600), QPoint(0, 600)});
    painter.fillRect(QRect(0, 480, 600, 120), cover_sample);
    painter.setPen(Qt::white);
    QFont font = painter.font();
    font.setPixelSize(42);
    font.setBold(true);
    painter.setFont(font);
    painter.drawText(QPoint(38, 75), u"FIELD NOTES"_s);
    font.setPixelSize(20);
    font.setBold(false);
    painter.setFont(font);
    painter.drawText(QPoint(40, 110), u"THE TEST ENSEMBLE"_s);
  }

  view.SetAlbumBackground(QImage());
  const QImage empty_album = RenderedViewport(&view);
  view.SetAlbumBackground(artwork);
  ASSERT_TRUE(WaitForFade(&view));
  const QImage album = RenderedViewport(&view);
  EXPECT_NE(empty_album, album);
  EXPECT_NE(playlists, album);
  EXPECT_FALSE(view.property("default_background_enabled").toBool());
  const qreal ratio = album.devicePixelRatio();
  const QColor rendered = album.pixelColor(qRound((view.viewport()->width() - 40) * ratio),
                                           qRound((view.viewport()->height() - 40) * ratio));
  constexpr qreal opacity = AppearanceSettings::kDefaultBackgroundImageOpacityLevel / 100.0;
  EXPECT_NEAR(rendered.red(), cover_sample.red() * opacity + base.red() * (1.0 - opacity), 2);
  EXPECT_NEAR(rendered.green(), cover_sample.green() * opacity + base.green() * (1.0 - opacity), 2);
  EXPECT_NEAR(rendered.blue(), cover_sample.blue() * opacity + base.blue() * (1.0 - opacity), 2);

  // Verify that the synthetic dark theme also renders readable song text, not
  // just the cover. This part of the first title is outside the album image.
  const QRect first_title = view.visualRect(playlist.filter()->index(0, static_cast<int>(Playlist::Column::Title)));
  const QColor text = palette.color(QPalette::Text);
  for (const QImage &render : {playlists, album}) {
    int text_pixels = 0;
    for (int y = qRound(first_title.top() * ratio); y < qRound((first_title.bottom() + 1) * ratio); ++y) {
      for (int x = qRound(20 * ratio); x < qRound(180 * ratio); ++x) {
        const QColor pixel = render.pixelColor(x, y);
        if (qAbs(pixel.red() - text.red()) + qAbs(pixel.green() - text.green()) + qAbs(pixel.blue() - text.blue()) < 90) ++text_pixels;
      }
    }
    EXPECT_GT(text_pixels, 10) << "The first title should contain visible foreground pixels";
  }

  // The real stylesheet must also let the image show through both ordinary
  // and alternate rows, rather than only below an empty playlist.
  for (int row = 0; row < 2; ++row) {
    const QRect row_rect = view.visualRect(playlist.filter()->index(row, static_cast<int>(Playlist::Column::Title)));
    const int y = qRound(row_rect.center().y() * ratio);
    const int left = qRound((view.viewport()->width() - 140) * ratio);
    const int right = qRound((view.viewport()->width() - 20) * ratio);
    int visible_pixels = 0;
    for (int x = left; x < right; ++x) {
      const QColor before = empty_album.pixelColor(x, y);
      const QColor after = album.pixelColor(x, y);
      if (qAbs(before.red() - after.red()) + qAbs(before.green() - after.green()) + qAbs(before.blue() - after.blue()) > 12) ++visible_pixels;
    }
    EXPECT_GT(visible_pixels, (right - left) / 2) << "row " << row;
  }

  view.ClearAlbumBackground();
  EXPECT_EQ(playlists, RenderedViewport(&view));
  EXPECT_EQ(AppearanceSettings::BackgroundImageType::Default, view.background_image_type());
  Settings settings;
  settings.beginGroup(AppearanceSettings::kSettingsGroup);
  EXPECT_FALSE(settings.contains(AppearanceSettings::kBackgroundImageOpacityLevel));
  EXPECT_FALSE(settings.contains(AppearanceSettings::kBackgroundImageType));

  // Optional test artifact export. The isolated local runner sets this to a
  // workspace directory; normal CI does not write screenshots.
  const QString export_path = QString::fromLocal8Bit(qgetenv("JAGODA_TEST_SCREENSHOT_DIR"));
  if (!export_path.isEmpty()) {
    QDir directory(export_path);
    ASSERT_TRUE(directory.mkpath(u"."_s));
    const QString palette_name = dark ? u"dark"_s : u"light"_s;
    EXPECT_TRUE(playlists.save(directory.filePath(u"playlists-default-"_s + palette_name + u".png"_s)));
    EXPECT_TRUE(album.save(directory.filePath(u"album-default-"_s + palette_name + u".png"_s)));
  }

}

INSTANTIATE_TEST_SUITE_P(LightAndDark, PlaylistViewDefaultAlbumBackgroundTest, ::testing::Bool());

}  // namespace

// Regression test: the current track bar was created when the palette changed, also when the row height wasn't known yet, so the bar was created without pixmaps.
// When the bar was disabled, the row height was set when the current row was drawn without the bar, so when the bar was enabled, it was drawn with the empty pixmaps.
TEST_F(PlaylistViewTest, CurrentTrackBarDrawnAfterPaletteChange) {

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, false);
    s.setValue(PlaylistSettings::kGlowEffect, false);
    s.endGroup();
  }

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeSong(u"Album"_s));
  playlist.set_current_row(0);

  const QPalette original_palette = QApplication::palette();
  PlaylistView view;
  // The bar is colored with the highlight color of the application palette.
  QPalette palette = original_palette;
  palette.setColor(QPalette::Highlight, Qt::red);
  QApplication::setPalette(palette);

  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) {
    QApplication::setPalette(original_palette);
    return;
  }

  // The selection is drawn with the highlight color too.
  view.selectionModel()->clear();

  // Returns true when the current row has the color of the bar.
  const auto row_has_bar = [&view, &playlist]() {
    const QRect row_rect = view.visualRect(playlist.filter()->index(0, 0));
    const QImage image = view.viewport()->grab().toImage();
    const qreal device_pixel_ratio = image.devicePixelRatio();
    const int y = static_cast<int>(row_rect.center().y() * device_pixel_ratio);
    for (int x = 0; x < image.width(); ++x) {
      if (IsRed(image.pixelColor(x, y))) return true;
    }
    return false;
  };

  EXPECT_FALSE(row_has_bar());

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.endGroup();
  }
  view.ReloadSettings();
  EXPECT_TRUE(row_has_bar());

  QApplication::setPalette(original_palette);

}

// Regression test: the columns which can be edited were taken from the first row, when it couldn't be edited, like a CUE track, pressing Tab while editing another row crashed.
TEST_F(PlaylistViewTest, TabMovesToNextEditableColumnWhenFirstRowCantBeEdited) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeCueSong(u"CUE track"_s) << MakeEditableSong(u"Song"_s));
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);

  const QModelIndex title_idx = playlist.filter()->index(1, static_cast<int>(Playlist::Column::Title));
  const QModelIndex artist_idx = playlist.filter()->index(1, static_cast<int>(Playlist::Column::Artist));

  QWidget *editor = Edit(&view, title_idx);
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Tab);
  EXPECT_EQ(view.currentIndex(), artist_idx);
  EXPECT_TRUE(IsEditing(&view));

  editor = view.indexWidget(artist_idx);
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Backtab, Qt::ShiftModifier);
  EXPECT_EQ(view.currentIndex(), title_idx);
  EXPECT_TRUE(IsEditing(&view));

}

// Tab in the last editable column continues in the next row, when that row can't be edited, editing ends.
TEST_F(PlaylistViewTest, TabEndsEditingBeforeRowWhichCantBeEdited) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  playlist.InsertSongs(SongList() << MakeCueSong(u"First CUE track"_s) << MakeEditableSong(u"First song"_s) << MakeEditableSong(u"Second song"_s) << MakeCueSong(u"Second CUE track"_s));
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;
  ShowOnlyTitleArtistAndLength(&view);

  // From the last editable column of a row to the first editable column of the next row, and back.
  QWidget *editor = Edit(&view, playlist.filter()->index(1, static_cast<int>(Playlist::Column::Artist)));
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Tab);
  const QModelIndex second_song_title_idx = playlist.filter()->index(2, static_cast<int>(Playlist::Column::Title));
  EXPECT_EQ(view.currentIndex(), second_song_title_idx);
  EXPECT_TRUE(IsEditing(&view));

  editor = view.indexWidget(second_song_title_idx);
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Backtab, Qt::ShiftModifier);
  EXPECT_EQ(view.currentIndex(), playlist.filter()->index(1, static_cast<int>(Playlist::Column::Artist)));
  EXPECT_TRUE(IsEditing(&view));

  // The next row is a CUE track.
  editor = Edit(&view, playlist.filter()->index(2, static_cast<int>(Playlist::Column::Artist)));
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Tab);
  EXPECT_FALSE(IsEditing(&view));

  // The previous row is a CUE track.
  editor = Edit(&view, playlist.filter()->index(1, static_cast<int>(Playlist::Column::Title)));
  ASSERT_NE(editor, nullptr);
  QTest::keyClick(editor, Qt::Key_Backtab, Qt::ShiftModifier);
  EXPECT_FALSE(IsEditing(&view));

}

// The ranges of a selection are removed separately, they're undone as one step, but not together with an earlier removal.
TEST_F(PlaylistViewTest, RemoveSelectedIsOneUndoStep) {

  Playlist playlist(nullptr, nullptr, nullptr, nullptr, nullptr, 1);
  SongList songs;
  for (const QString &album : {u"One"_s, u"Two"_s, u"Three"_s, u"Four"_s, u"Five"_s, u"Six"_s}) songs << MakeSong(album);
  playlist.InsertSongs(songs);
  PlaylistView view;
  ShowView(&playlist, &view);
  if (::testing::Test::HasFatalFailure()) return;

  const auto albums = [&playlist]() {
    QStringList ret;
    for (int row = 0; row < playlist.rowCount(); ++row) ret << playlist.item_at(row)->EffectiveMetadata().album();
    return ret;
  };

  // An earlier removal.
  ASSERT_TRUE(playlist.removeRows(5, 1));

  QItemSelection selection;
  selection.select(playlist.filter()->index(0, 0), playlist.filter()->index(0, 0));
  selection.select(playlist.filter()->index(2, 0), playlist.filter()->index(3, 0));
  view.selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  view.RemoveSelected();
  ASSERT_EQ(QStringList() << u"Two"_s << u"Five"_s, albums());

  ASSERT_TRUE(playlist.undo_stack()->canUndo());
  EXPECT_EQ(u"remove 3 songs"_s, playlist.undo_stack()->undoText());
  playlist.undo_stack()->undo();
  EXPECT_EQ(QStringList() << u"One"_s << u"Two"_s << u"Three"_s << u"Four"_s << u"Five"_s, albums());

  ASSERT_TRUE(playlist.undo_stack()->canUndo());
  EXPECT_EQ(u"remove 1 songs"_s, playlist.undo_stack()->undoText());
  playlist.undo_stack()->undo();
  EXPECT_EQ(QStringList() << u"One"_s << u"Two"_s << u"Three"_s << u"Four"_s << u"Five"_s << u"Six"_s, albums());

}
