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

#include <QMap>
#include <QColor>
#include <QPalette>

#include "core/appearance.h"
#include "core/themetokens.h"

namespace {

QPalette PaletteFromColors(const QMap<QPalette::ColorRole, QColor> &colors) {

  QPalette palette;
  for (QMap<QPalette::ColorRole, QColor>::const_iterator it = colors.constBegin(); it != colors.constEnd(); ++it) {
    palette.setColor(it.key(), it.value());
  }
  return palette;

}

const QColor kBerry(0xC8, 0x26, 0x4A);

}  // namespace

TEST(ThemeTokensTest, ContrastRatio) {

  EXPECT_NEAR(21.0F, ThemeTokens::ContrastRatio(QColor(Qt::black), QColor(Qt::white)), 0.01F);
  EXPECT_NEAR(1.0F, ThemeTokens::ContrastRatio(kBerry, kBerry), 0.001F);

}

TEST(ThemeTokensTest, WarmLightTokens) {

  const ThemeTokens tokens = ThemeTokens::FromPalette(PaletteFromColors(Appearance::WarmLightColors()), kBerry);

  EXPECT_FALSE(tokens.dark);
  EXPECT_EQ(QColor(0xF2, 0xF0, 0xEB), tokens.rail);
  // The drawer uses the alternate base of the warm color set.
  EXPECT_EQ(QColor(0xF8, 0xF7, 0xF4), tokens.side);
  EXPECT_EQ(kBerry, tokens.accent);
  EXPECT_EQ(QColor(Qt::white), tokens.on_accent);

}

TEST(ThemeTokensTest, WarmDarkTokens) {

  const ThemeTokens tokens = ThemeTokens::FromPalette(PaletteFromColors(Appearance::WarmDarkColors()), kBerry);

  EXPECT_TRUE(tokens.dark);
  EXPECT_EQ(QColor(0x12, 0x11, 0x10), tokens.rail);
  EXPECT_EQ(QColor(0x1B, 0x1A, 0x18), tokens.side);

}

// The muted text is used for counts and column headers, it must stay readable on the rail with any palette.
class ThemeTokensContrastTest : public ::testing::TestWithParam<bool> {};

TEST_P(ThemeTokensContrastTest, TextIsReadableOnTheRail) {

  const QMap<QPalette::ColorRole, QColor> &colors = GetParam() ? Appearance::WarmDarkColors() : Appearance::WarmLightColors();
  const ThemeTokens tokens = ThemeTokens::FromPalette(PaletteFromColors(colors), kBerry);

  EXPECT_GE(ThemeTokens::ContrastRatio(tokens.text, tokens.rail), 4.5F);
  EXPECT_GE(ThemeTokens::ContrastRatio(tokens.text_secondary, tokens.rail), 4.5F);
  EXPECT_GE(ThemeTokens::ContrastRatio(tokens.text_muted, tokens.rail), 4.5F);
  EXPECT_GE(ThemeTokens::ContrastRatio(tokens.accent_text, tokens.rail), 4.5F);

}

INSTANTIATE_TEST_SUITE_P(LightAndDark, ThemeTokensContrastTest, ::testing::Bool());

// A low contrast palette is corrected, so the text stays readable with custom colors too.
// Item views can use another pair of colors than the window, like a dark list in a light window, selected rows use the colors of the item views.
TEST(ThemeTokensTest, SelectedRowsUseTheColorsOfItemViews) {

  QPalette palette;
  palette.setColor(QPalette::Window, Qt::white);
  palette.setColor(QPalette::WindowText, Qt::black);
  palette.setColor(QPalette::Base, QColor(0x20, 0x20, 0x20));
  palette.setColor(QPalette::Text, Qt::white);

  const ThemeTokens tokens = ThemeTokens::FromPalette(palette, QColor(0xC8, 0x26, 0x4A));
  EXPECT_GE(ThemeTokens::ContrastRatio(tokens.selected_text, tokens.selection), 4.5F);
  // The selection is a shade of the base, about 1.5 in contrast to it, a selection with the colors of the white window would be above 10.
  EXPECT_LT(ThemeTokens::ContrastRatio(tokens.selection, palette.color(QPalette::Base)), 2.0F);

}

TEST(ThemeTokensTest, MutedTextIsCorrectedOnLowContrastPalettes) {

  QPalette palette;
  palette.setColor(QPalette::Window, QColor(0x80, 0x80, 0x80));
  palette.setColor(QPalette::WindowText, QColor(0x10, 0x10, 0x10));
  palette.setColor(QPalette::Base, QColor(0x88, 0x88, 0x88));
  palette.setColor(QPalette::AlternateBase, QColor(0x88, 0x88, 0x88));

  const ThemeTokens tokens = ThemeTokens::FromPalette(palette, kBerry);
  EXPECT_GE(ThemeTokens::ContrastRatio(tokens.text_muted, tokens.rail), 4.5F);

}
