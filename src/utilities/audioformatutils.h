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

#ifndef AUDIOFORMATUTILS_H
#define AUDIOFORMATUTILS_H

#include "config.h"

#include <QString>

class Song;

namespace Utilities {

// The format of the song for the badge in the playing bar: "FLAC 24/96" for lossless files, "MP3 320" for lossy files and "DSD64" for DSD.
// Values which aren't known are left out, so the text is empty when nothing is known.
QString AudioFormatShortText(const Song &song);

// The format with units for the tooltip of the badge, like "FLAC · 24-bit / 96 kHz · 2541 kbps".
QString AudioFormatLongText(const Song &song);

}  // namespace Utilities

#endif  // AUDIOFORMATUTILS_H
