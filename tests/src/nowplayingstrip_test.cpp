/*
 * Strawberry Music Player
 * Copyright 2026, jagodamsuic contributors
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
#include <QUrl>
#include <QImage>
#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QToolButton>
#include <QSignalSpy>

#include "core/song.h"
#include "widgets/nowplayingstrip.h"

using namespace Qt::Literals::StringLiterals;

namespace {

Song MakeSong() {

  Song song(Song::Source::LocalFile);
  song.set_url(QUrl(u"file:///music/glass-harbor.flac"_s));
  song.set_title(u"Glass Harbor"_s);
  song.set_artist(u"Mira Kessel"_s);
  song.set_album(u"Paper Lanterns"_s);
  song.set_filetype(Song::FileType::FLAC);
  song.set_bitdepth(24);
  song.set_samplerate(96000);
  song.set_bitrate(2541);
  song.set_valid(true);
  return song;

}

}  // namespace

TEST(NowPlayingStripTest, ShowsTheSongAndItsFormat) {

  NowPlayingStrip strip;
  strip.SongChanged(MakeSong());

  EXPECT_EQ(u"Glass Harbor"_s, strip.title_text());
  EXPECT_EQ(u"Mira Kessel · Paper Lanterns"_s, strip.subtitle_text());
  EXPECT_FALSE(strip.format_badge()->isHidden());
  EXPECT_EQ(u"FLAC 24/96"_s, strip.format_badge()->text());
  EXPECT_TRUE(strip.format_badge()->toolTip().contains(u"24-bit / 96 kHz"_s));
  EXPECT_EQ(u"FLAC · 24-bit / 96 kHz · 2541 kbps"_s, strip.format_badge()->accessibleName());

}

TEST(NowPlayingStripTest, SubtitleLeavesOutWhatIsUnknown) {

  NowPlayingStrip strip;
  Song song = MakeSong();
  song.set_album(QString());
  strip.SongChanged(song);

  EXPECT_EQ(u"Mira Kessel"_s, strip.subtitle_text());

}

// A metadata update for the same song, like a stream reporting its format, updates the badge.
TEST(NowPlayingStripTest, MetadataUpdateChangesTheBadge) {

  NowPlayingStrip strip;
  Song song = MakeSong();
  song.set_filetype(Song::FileType::Stream);
  song.set_bitdepth(0);
  song.set_samplerate(0);
  song.set_bitrate(0);
  strip.SongChanged(song);
  EXPECT_TRUE(strip.format_badge()->isHidden());

  song.set_bitrate(320);
  song.set_samplerate(44100);
  strip.SongChanged(song);
  EXPECT_FALSE(strip.format_badge()->isHidden());
  EXPECT_EQ(u"320 kbps"_s, strip.format_badge()->text());

}

// The badge can be turned off in the settings, it comes back with the format of the playing song.
TEST(NowPlayingStripTest, FormatBadgeCanBeTurnedOff) {

  NowPlayingStrip strip;
  strip.SongChanged(MakeSong());
  ASSERT_FALSE(strip.format_badge()->isHidden());

  strip.SetFormatBadgeEnabled(false);
  EXPECT_TRUE(strip.format_badge()->isHidden());
  strip.SongChanged(MakeSong());
  EXPECT_TRUE(strip.format_badge()->isHidden());

  strip.SetFormatBadgeEnabled(true);
  EXPECT_FALSE(strip.format_badge()->isHidden());
  EXPECT_EQ(u"FLAC 24/96"_s, strip.format_badge()->text());

}

TEST(NowPlayingStripTest, StoppedClearsTheSong) {

  NowPlayingStrip strip;
  strip.SongChanged(MakeSong());
  strip.Stopped();

  EXPECT_TRUE(strip.title_text().isEmpty());
  EXPECT_TRUE(strip.subtitle_text().isEmpty());
  EXPECT_TRUE(strip.format_badge()->isHidden());

}

TEST(NowPlayingStripTest, ClickingTheBadgeAsksForTheDetails) {

  NowPlayingStrip strip;
  strip.SongChanged(MakeSong());

  QSignalSpy spy(&strip, &NowPlayingStrip::FormatBadgeClicked);
  strip.format_badge()->click();
  EXPECT_EQ(1, spy.count());

}

// Regression test: the strip was as high as the cover, so with a large font the title and the line below it were cut off.
TEST(NowPlayingStripTest, HeightFitsTheText) {

  NowPlayingStrip strip;
  QFont font = strip.font();
  font.setPixelSize(30);
  strip.setFont(font);

  QFont title_font = font;
  title_font.setWeight(QFont::DemiBold);
  const int text_height = QFontMetrics(title_font).height() + QFontMetrics(font).height();
  EXPECT_GE(strip.sizeHint().height(), text_height);
  EXPECT_GE(strip.minimumSizeHint().height(), text_height);

  // With a small font the cover sets the height.
  font.setPixelSize(8);
  strip.setFont(font);
  EXPECT_EQ(NowPlayingStrip::kCoverSize, strip.sizeHint().height());

}

// Regression test: a cover which isn't square was squeezed into the square, now the middle of it is shown.
TEST(NowPlayingStripTest, WideCoverIsCroppedNotSqueezed) {

  NowPlayingStrip strip;
  strip.resize(400, NowPlayingStrip::kCoverSize);
  strip.SongChanged(MakeSong());

  // Blue at the sides, red in the square in the middle.
  QImage image(200, 100, QImage::Format_ARGB32);
  image.fill(Qt::blue);
  {
    QPainter painter(&image);
    painter.fillRect(50, 0, 100, 100, Qt::red);
  }
  strip.AlbumCoverLoaded(MakeSong(), image);
  ASSERT_TRUE(strip.has_cover());

  const QImage strip_image = strip.grab().toImage();
  const int y = NowPlayingStrip::kCoverSize / 2;
  for (const int x : { 2, NowPlayingStrip::kCoverSize - 3 }) {
    const QColor color = strip_image.pixelColor(x, y);
    EXPECT_GT(color.red(), color.blue() + 100) << x << " " << color.name().toStdString();
  }

}

// A cover of a song which isn't playing anymore is ignored.
TEST(NowPlayingStripTest, CoverOfAnotherSongIsIgnored) {

  NowPlayingStrip strip;
  strip.resize(400, NowPlayingStrip::kCoverSize);
  strip.SongChanged(MakeSong());

  Song other_song = MakeSong();
  other_song.set_url(QUrl(u"file:///music/another.flac"_s));
  QImage image(8, 8, QImage::Format_ARGB32);
  image.fill(Qt::red);
  strip.AlbumCoverLoaded(other_song, image);
  EXPECT_FALSE(strip.has_cover());

  strip.AlbumCoverLoaded(MakeSong(), image);
  EXPECT_TRUE(strip.has_cover());

  strip.Stopped();
  EXPECT_FALSE(strip.has_cover());

}
