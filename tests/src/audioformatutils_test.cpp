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

#include "core/song.h"
#include "utilities/audioformatutils.h"

using namespace Qt::Literals::StringLiterals;

namespace {

Song MakeSong(const Song::FileType filetype, const int bitdepth, const int samplerate, const int bitrate) {

  Song song;
  song.set_filetype(filetype);
  song.set_bitdepth(bitdepth);
  song.set_samplerate(samplerate);
  song.set_bitrate(bitrate);
  return song;

}

}  // namespace

TEST(AudioFormatUtilsTest, LosslessShowsBitDepthAndSampleRate) {

  EXPECT_EQ(u"FLAC 24/96"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::FLAC, 24, 96000, 2541)));
  EXPECT_EQ(u"FLAC 16/44.1"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::FLAC, 16, 44100, 905)));
  EXPECT_EQ(u"FLAC 24/192"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::FLAC, 24, 192000, 4918)));
  EXPECT_EQ(u"ALAC 24/88.2"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::ALAC, 24, 88200, 0)));
  EXPECT_EQ(u"WAV 16/48"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::WAV, 16, 48000, 1536)));

}

TEST(AudioFormatUtilsTest, LossyShowsTheBitrate) {

  EXPECT_EQ(u"MP3 320"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::MPEG, 0, 44100, 320)));
  EXPECT_EQ(u"Opus 160"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::OggOpus, 0, 48000, 160)));
  EXPECT_EQ(u"AAC 256"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::MP4, 0, 44100, 256)));

}

TEST(AudioFormatUtilsTest, DsdShowsTheRate) {

  EXPECT_EQ(u"DSD64"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::DSF, 1, 2822400, 5645)));
  EXPECT_EQ(u"DSD128"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::DSDIFF, 1, 5644800, 0)));
  EXPECT_EQ(u"DSD"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::DSF, 0, 0, 0)));

}

// Values which aren't known are left out, never guessed.
TEST(AudioFormatUtilsTest, UnknownValuesAreLeftOut) {

  EXPECT_EQ(u"FLAC"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::FLAC, 0, 0, 0)));
  EXPECT_EQ(u"FLAC 44.1 kHz"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::FLAC, 0, 44100, 0)));
  EXPECT_EQ(u"MP3"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::MPEG, 0, 0, 0)));
  EXPECT_TRUE(Utilities::AudioFormatShortText(MakeSong(Song::FileType::Unknown, 0, 0, 0)).isEmpty());
  EXPECT_TRUE(Utilities::AudioFormatLongText(MakeSong(Song::FileType::Unknown, 0, 0, 0)).isEmpty());

}

// A stream without a known codec still shows its bitrate, with the unit.
TEST(AudioFormatUtilsTest, Stream) {

  EXPECT_EQ(u"128 kbps"_s, Utilities::AudioFormatShortText(MakeSong(Song::FileType::Stream, 0, 44100, 128)));
  EXPECT_TRUE(Utilities::AudioFormatShortText(MakeSong(Song::FileType::Stream, 0, 0, 0)).isEmpty());

}

TEST(AudioFormatUtilsTest, LongText) {

  EXPECT_EQ(u"FLAC · 24-bit / 96 kHz · 2541 kbps"_s, Utilities::AudioFormatLongText(MakeSong(Song::FileType::FLAC, 24, 96000, 2541)));
  EXPECT_EQ(u"MPEG · 44.1 kHz · 320 kbps"_s, Utilities::AudioFormatLongText(MakeSong(Song::FileType::MPEG, 0, 44100, 320)));
  EXPECT_EQ(u"DSD64 · 2.8224 MHz"_s, Utilities::AudioFormatLongText(MakeSong(Song::FileType::DSF, 1, 2822400, 0)));

}
