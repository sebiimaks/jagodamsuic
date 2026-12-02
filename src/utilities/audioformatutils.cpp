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

#include <QObject>
#include <QString>
#include <QStringList>

#include "core/song.h"
#include "audioformatutils.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// DSD rates are multiples of 44.1 or 48 kHz, DSD64 is 64 times 44.1 kHz.
constexpr int kDsdMinimumMultiple = 32;

// A short name for the codec, Song::TextForFiletype() is too long for the badge, like "MP4 AAC" and "Monkey's Audio".
QString ShortCodecName(const Song::FileType filetype) {

  switch (filetype) {
    case Song::FileType::WAV:       return u"WAV"_s;
    case Song::FileType::FLAC:      return u"FLAC"_s;
    case Song::FileType::OggFlac:   return u"FLAC"_s;
    case Song::FileType::WavPack:   return u"WavPack"_s;
    case Song::FileType::OggVorbis: return u"Vorbis"_s;
    case Song::FileType::OggOpus:   return u"Opus"_s;
    case Song::FileType::OggSpeex:  return u"Speex"_s;
    case Song::FileType::MPEG:      return u"MP3"_s;
    case Song::FileType::MP4:       return u"AAC"_s;
    case Song::FileType::ASF:       return u"WMA"_s;
    case Song::FileType::AIFF:      return u"AIFF"_s;
    case Song::FileType::MPC:       return u"MPC"_s;
    case Song::FileType::TrueAudio: return u"TTA"_s;
    case Song::FileType::DSF:       return u"DSD"_s;
    case Song::FileType::DSDIFF:    return u"DSD"_s;
    case Song::FileType::PCM:       return u"PCM"_s;
    case Song::FileType::APE:       return u"APE"_s;
    case Song::FileType::MOD:
    case Song::FileType::S3M:
    case Song::FileType::XM:
    case Song::FileType::IT:        return u"Module"_s;
    case Song::FileType::SPC:       return u"SPC"_s;
    case Song::FileType::VGM:       return u"VGM"_s;
    case Song::FileType::ALAC:      return u"ALAC"_s;
    case Song::FileType::CDDA:      return u"CD"_s;
    default:                        return QString();
  }

}

bool IsDsd(const Song &song) {

  return song.filetype() == Song::FileType::DSF || song.filetype() == Song::FileType::DSDIFF;

}

// The DSD rate as a multiple of 44.1 or 48 kHz, like 64 for DSD64, or 0 when the sample rate isn't one.
int DsdMultiple(const int samplerate) {

  if (samplerate <= 0) return 0;
  if (samplerate % 44100 == 0 && samplerate / 44100 >= kDsdMinimumMultiple) return samplerate / 44100;
  if (samplerate % 48000 == 0 && samplerate / 48000 >= kDsdMinimumMultiple) return samplerate / 48000;
  return 0;

}

// The sample rate in kHz, without decimals when there are none: "96", "44.1", "88.2".
QString KiloHertz(const int samplerate) {

  return QString::number(static_cast<double>(samplerate) / 1000.0, 'g', 6);

}

}  // namespace

namespace Utilities {

QString AudioFormatShortText(const Song &song) {

  if (IsDsd(song)) {
    const int multiple = DsdMultiple(song.samplerate());
    return multiple > 0 ? u"DSD"_s + QString::number(multiple) : u"DSD"_s;
  }

  QStringList parts;
  const QString codec = ShortCodecName(song.filetype());
  if (!codec.isEmpty()) {
    parts << codec;
  }

  if (song.IsFileLossless()) {
    if (song.bitdepth() > 0 && song.samplerate() > 0) {
      parts << QString::number(song.bitdepth()) + QLatin1Char('/') + KiloHertz(song.samplerate());
    }
    else if (song.samplerate() > 0) {
      parts << KiloHertz(song.samplerate()) + u" kHz"_s;
    }
  }
  else if (song.bitrate() > 0) {
    // Without the codec, as for some streams, the unit says what the number is.
    parts << (codec.isEmpty() ? QString::number(song.bitrate()) + u" kbps"_s : QString::number(song.bitrate()));
  }

  return parts.join(QLatin1Char(' '));

}

QString AudioFormatLongText(const Song &song) {

  QStringList parts;

  if (IsDsd(song)) {
    parts << AudioFormatShortText(song);
    if (song.samplerate() > 0) {
      parts << QObject::tr("%1 MHz").arg(QString::number(static_cast<double>(song.samplerate()) / 1000000.0, 'g', 6));
    }
    return parts.join(u" · "_s);
  }

  if (song.filetype() != Song::FileType::Unknown && song.filetype() != Song::FileType::Stream) {
    parts << Song::TextForFiletype(song.filetype());
  }

  if (song.bitdepth() > 0 && song.samplerate() > 0) {
    parts << QObject::tr("%1-bit / %2 kHz").arg(song.bitdepth()).arg(KiloHertz(song.samplerate()));
  }
  else if (song.samplerate() > 0) {
    parts << QObject::tr("%1 kHz").arg(KiloHertz(song.samplerate()));
  }

  if (song.bitrate() > 0) {
    parts << QObject::tr("%1 kbps").arg(song.bitrate());
  }

  return parts.join(u" · "_s);

}

}  // namespace Utilities
