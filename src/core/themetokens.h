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

#ifndef THEMETOKENS_H
#define THEMETOKENS_H

#include "config.h"

#include <QColor>

class QPalette;

// The colors of the compact main window, derived from a palette and the accent color.
// The stylesheet uses them as %token-<name> placeholders, and custom painted widgets use them directly, so both always match.
struct ThemeTokens {
  ThemeTokens();

  static ThemeTokens FromPalette(const QPalette &palette, const QColor &accent_color);

  // The contrast ratio between two colors as defined by WCAG, from 1 for the same color to 21 for black on white.
  static float ContrastRatio(const QColor &color1, const QColor &color2);

  // Mixes color2 into color1, amount is the share of color2 from 0 to 1.
  static QColor Mix(const QColor &color1, const QColor &color2, const float amount);

  // Text and icon color that reads best on the given background, white or near black.
  static QColor ForegroundOn(const QColor &background);

  bool dark;
  QColor rail;            // Navigation rail, header and playing bar.
  QColor side;            // The drawer next to the rail.
  QColor field;           // Search fields.
  QColor line;            // Dividers.
  QColor track;           // Slider tracks.
  QColor hover;           // Hovered controls, translucent.
  QColor press;           // Pressed and selected controls, translucent.
  QColor selection;       // Selected rows in item views, opaque.
  QColor selected_text;   // Text of selected rows in item views.
  QColor text;            // Primary text.
  QColor text_secondary;  // Secondary text, such as the artist below a title.
  QColor text_muted;      // Counts, hints and column headers, still readable on the rail.
  QColor accent;          // Play button, slider fill and the active indicator.
  QColor on_accent;       // Text and icons on the accent.
  QColor accent_soft;     // The active rail item and the playing row, translucent.
  QColor accent_text;     // Accent colored text, readable on the rail.
};

#endif  // THEMETOKENS_H
