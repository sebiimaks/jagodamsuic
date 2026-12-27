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

#include <QString>
#include <QStringList>
#include <QUrl>

#include "core/song.h"
#include "collection/collectionview.h"

using namespace Qt::Literals::StringLiterals;

namespace {

Song MakeSong(const QString &artist, const QString &album, const QString &filename) {

  Song song;
  song.Init(u"Title"_s, artist, album, 123);
  song.set_url(QUrl::fromLocalFile(filename));
  return song;

}

// "Show in various artists" once offered to include every album with the same name.
TEST(CollectionViewTest, OtherArtistsOfAlbumAreFromTheSameDirectory) {

  const SongList selected_songs = SongList() << MakeSong(u"Queen"_s, u"Greatest Hits"_s, u"/music/Greatest Hits/01.flac"_s);
  const SongList album_songs = SongList() << selected_songs
                                          << MakeSong(u"David Bowie"_s, u"Greatest Hits"_s, u"/music/Greatest Hits/02.flac"_s)
                                          << MakeSong(u"David Bowie"_s, u"Greatest Hits"_s, u"/music/Greatest Hits/03.flac"_s)
                                          << MakeSong(u"ABBA"_s, u"Greatest Hits"_s, u"/music/ABBA/Greatest Hits/01.flac"_s);

  const auto artists = CollectionView::AlbumArtistsByDirectory(selected_songs, album_songs);
  ASSERT_EQ(1, artists.size());
  EXPECT_EQ(QStringList({u"Queen"_s, u"David Bowie"_s}), artists.first());

}

TEST(CollectionViewTest, IncludesEachArtistOnlyOnce) {

  const SongList selected_songs = SongList() << MakeSong(u"Queen"_s, u"Album"_s, u"/music/Album/01.flac"_s)
                                             << MakeSong(u"David Bowie"_s, u"Album"_s, u"/music/Album/02.flac"_s);
  const SongList album_songs = SongList() << selected_songs
                                          << MakeSong(u"Queen"_s, u"Album"_s, u"/music/Album/03.flac"_s)
                                          << MakeSong(u"ABBA"_s, u"Album"_s, u"/music/Album/04.flac"_s);

  const auto artists = CollectionView::AlbumArtistsByDirectory(selected_songs, album_songs);
  ASSERT_EQ(1, artists.size());
  EXPECT_EQ(QStringList({u"Queen"_s, u"David Bowie"_s, u"ABBA"_s}), artists.first());

}

TEST(CollectionViewTest, SelectionKeepsArtistsPairedWithTheirDirectories) {

  const SongList selected_songs = SongList() << MakeSong(u"Queen"_s, u"Album"_s, u"/music/a/01.flac"_s)
                                             << MakeSong(u"ABBA"_s, u"Album"_s, u"/music/b/01.flac"_s);
  const SongList album_songs = SongList() << selected_songs
                                          << MakeSong(u"Queen"_s, u"Album"_s, u"/music/b/02.flac"_s);

  const auto selected = CollectionView::AlbumArtistsByDirectory(selected_songs);
  ASSERT_EQ(2, selected.size());
  EXPECT_EQ(QStringList({u"Queen"_s}), selected.first());
  EXPECT_EQ(QStringList({u"ABBA"_s}), selected.last());

  const auto expanded = CollectionView::AlbumArtistsByDirectory(selected_songs, album_songs);
  ASSERT_EQ(2, expanded.size());
  EXPECT_EQ(selected.first(), expanded.first());
  EXPECT_EQ(QStringList({u"ABBA"_s, u"Queen"_s}), expanded.last());

}

}  // namespace
