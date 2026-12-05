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

#include <QApplication>
#include <QHeaderView>
#include <QModelIndex>
#include <QWidget>
#include <QColor>
#include <QPalette>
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

#include "core/settings.h"
#include "core/song.h"
#include "core/stylesheetloader.h"
#include "constants/appearancesettings.h"
#include "constants/playlistsettings.h"
#include "covermanager/albumcoverimageresult.h"
#include "covermanager/albumcoverloaderresult.h"
#include "playlist/playlist.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlistview.h"
#include "playlist/playlistdelegates.h"

using namespace Qt::Literals::StringLiterals;

namespace {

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

  static QColor BackgroundColor(PlaylistView *view) {
    const QImage image = view->viewport()->grab().toImage();
    return image.pixelColor(image.width() / 2, image.height() / 2);
  }

  static void SetRowDensity(const AppearanceSettings::RowDensity row_density) {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kRowDensity, static_cast<int>(row_density));
    s.endGroup();
  }

  static bool IsRed(const QColor &color) { return color.red() > color.green() + 100; }
  static bool IsGreen(const QColor &color) { return color.green() > color.red() + 100; }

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
  loader.SetStyleSheet(&window, u":/style/strawberry.css"_s);
  QObject::connect(&view, &PlaylistView::BackgroundPropertyChanged, &loader, &StyleSheetLoader::UpdateStyleSheets);
  ShowView(&playlist, &view);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(WaitForFade(&view));
  const QImage fallback = view.viewport()->grab().toImage();

  const Song song = MakeSong(u"Album"_s);
  Play(&view, song, Qt::red);
  EXPECT_EQ(fallback, view.viewport()->grab().toImage());
  // Enabling the option during playback uses the current cover without waiting for the next song.
  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageAlbumCoverWhenPlaying, true);
  }
  view.ReloadSettings();
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_TRUE(IsRed(BackgroundColor(&view)));
  EXPECT_NE(fallback, view.viewport()->grab().toImage());
  EXPECT_FALSE(view.property("default_background_enabled").toBool());
  EXPECT_FALSE(view.property("strawbs_background_enabled").toBool());

  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "Stopped", Qt::DirectConnection));
  ASSERT_TRUE(WaitForFade(&view));
  EXPECT_EQ(fallback, view.viewport()->grab().toImage());
  const Song missing_cover = MakeSong(u"Without artwork"_s);
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "SongChanged", Qt::DirectConnection, Q_ARG(Song, missing_cover)));
  DeliverCover(&view, missing_cover, Qt::blue, AlbumCoverLoaderResult::Type::Unset);
  EXPECT_EQ(fallback, view.viewport()->grab().toImage());

}

INSTANTIATE_TEST_SUITE_P(DefaultAndBlueberries, PlaylistViewBuiltInBackgroundTest,
                        ::testing::Values(AppearanceSettings::BackgroundImageType::Default, AppearanceSettings::BackgroundImageType::Strawbs));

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
