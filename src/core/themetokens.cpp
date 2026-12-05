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

#include <algorithm>
#include <cmath>

#include <QColor>
#include <QPalette>

#include "utilities/colorutils.h"
#include "themetokens.h"

namespace {

// The WCAG minimum contrast for normal text.
constexpr float kMinimumTextContrast = 4.5F;

// The accent used when none is configured, a blueberry indigo.
constexpr QRgb kFallbackAccent = 0x4F5BD5;

// Converts a gamma encoded sRGB channel to linear light.
float LinearChannel(const float channel) {

  return channel <= 0.04045F ? channel / 12.92F : std::pow((channel + 0.055F) / 1.055F, 2.4F);

}

// The relative luminance of the color as defined by WCAG, from 0 for black to 1 for white.
float RelativeLuminance(const QColor &color) {

  return 0.2126F * LinearChannel(color.redF()) + 0.7152F * LinearChannel(color.greenF()) + 0.0722F * LinearChannel(color.blueF());

}

QColor WithAlpha(const QColor &color, const int alpha) {

  QColor result(color);
  result.setAlpha(alpha);
  return result;

}

// Moves the color toward the target color until it has at least the minimum text contrast against the background.
QColor WithTextContrast(const QColor &color, const QColor &target, const QColor &background) {

  QColor result(color);
  for (int i = 0; i < 20 && ThemeTokens::ContrastRatio(result, background) < kMinimumTextContrast; ++i) {
    result = ThemeTokens::Mix(result, target, 0.15F);
  }
  return result;

}

}  // namespace

ThemeTokens::ThemeTokens() : dark(false) {}

float ThemeTokens::ContrastRatio(const QColor &color1, const QColor &color2) {

  const float luminance1 = RelativeLuminance(color1);
  const float luminance2 = RelativeLuminance(color2);
  return (std::max(luminance1, luminance2) + 0.05F) / (std::min(luminance1, luminance2) + 0.05F);

}

QColor ThemeTokens::Mix(const QColor &color1, const QColor &color2, const float amount) {

  const float share = std::clamp(amount, 0.0F, 1.0F);
  return QColor::fromRgbF(color1.redF() * (1.0F - share) + color2.redF() * share, color1.greenF() * (1.0F - share) + color2.greenF() * share, color1.blueF() * (1.0F - share) + color2.blueF() * share);

}

QColor ThemeTokens::ForegroundOn(const QColor &background) {

  const QColor white(Qt::white);
  const QColor near_black(0x14, 0x14, 0x16);
  return ContrastRatio(white, background) >= ContrastRatio(near_black, background) ? white : near_black;

}

ThemeTokens ThemeTokens::FromPalette(const QPalette &palette, const QColor &accent_color) {

  ThemeTokens tokens;

  const QColor window_color = palette.color(QPalette::Window);
  const QColor base_color = palette.color(QPalette::Base);
  const QColor alternate_base_color = palette.color(QPalette::AlternateBase);
  const QColor text_color = palette.color(QPalette::WindowText);
  const bool is_dark = Utilities::IsPaletteDark(palette, QPalette::Window, QPalette::WindowText);

  tokens.dark = is_dark;
  tokens.rail = window_color;
  // The alternate base works as the drawer color when it's a slight shift from the base, as in the warm color set.
  // Some palettes use the same color, or an opaque grey, then the drawer is placed between the window and the base.
  const float alternate_difference = Utilities::ColorDifference(alternate_base_color, base_color);
  tokens.side = alternate_difference > 0.005F && alternate_difference < 0.08F ? alternate_base_color : Mix(window_color, base_color, 0.5F);
  tokens.field = palette.color(QPalette::Button);
  tokens.line = Mix(window_color, text_color, is_dark ? 0.12F : 0.07F);
  tokens.track = Mix(window_color, text_color, is_dark ? 0.18F : 0.12F);
  tokens.hover = WithAlpha(text_color, is_dark ? 16 : 14);
  tokens.press = WithAlpha(text_color, is_dark ? 26 : 23);
  // Item views use the base and text colors, which can be another pair than the window and its text, like dark lists in a light window.
  const QColor item_text_color = palette.color(QPalette::Text);
  const bool is_base_dark = Utilities::IsPaletteDark(palette, QPalette::Base, QPalette::Text);
  tokens.selection = Mix(base_color, item_text_color, is_base_dark ? 0.14F : 0.08F);
  tokens.selected_text = WithTextContrast(item_text_color, ForegroundOn(tokens.selection), tokens.selection);
  tokens.text = text_color;
  tokens.text_secondary = WithTextContrast(Mix(text_color, window_color, 0.28F), text_color, window_color);
  tokens.text_muted = WithTextContrast(Mix(text_color, window_color, 0.45F), text_color, window_color);

  tokens.accent = accent_color.isValid() ? accent_color : QColor(kFallbackAccent);
  tokens.on_accent = ForegroundOn(tokens.accent);
  tokens.accent_soft = WithAlpha(tokens.accent, is_dark ? 56 : 26);
  const QColor accent_target = is_dark ? QColor(Qt::white) : QColor(Qt::black);
  tokens.accent_text = WithTextContrast(Mix(tokens.accent, accent_target, is_dark ? 0.45F : 0.14F), accent_target, window_color);

  return tokens;

}
