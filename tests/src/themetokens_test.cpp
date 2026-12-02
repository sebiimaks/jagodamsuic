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
#include <QApplication>
#include <QColor>
#include <QFrame>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionTab>
#include <QTabBar>

#include "core/appearance.h"
#include "core/stylesheetloader.h"
#include "core/symboliciconengine.h"
#include "core/themetokens.h"

using namespace Qt::Literals::StringLiterals;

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

namespace {

// Exercise the real stylesheet on Qt widgets. The QLineEdit also covers the Linux/Windows filter on macOS, where SearchField is native.
class PlaylistHeaderPaletteTest : public ::testing::TestWithParam<bool> {
 protected:
  void SetUp() override {
    original_palette_ = QApplication::palette();
    original_style_ = QApplication::style()->name();
    QApplication::setStyle(u"Fusion"_s);

    palette_ = QApplication::style()->standardPalette();
    const QColor window_color = GetParam() ? QColor(0x20, 0x20, 0x20) : QColor(Qt::white);
    const QColor window_text = GetParam() ? QColor(Qt::white) : QColor(Qt::black);
    const QColor base_color = GetParam() ? QColor(Qt::white) : QColor(0x20, 0x20, 0x20);
    const QColor text_color = GetParam() ? QColor(Qt::black) : QColor(Qt::white);
    palette_.setColor(QPalette::Window, window_color);
    palette_.setColor(QPalette::WindowText, window_text);
    palette_.setColor(QPalette::Button, window_color);
    palette_.setColor(QPalette::ButtonText, window_text);
    palette_.setColor(QPalette::Base, base_color);
    palette_.setColor(QPalette::Text, text_color);
    palette_.setColor(QPalette::PlaceholderText, GetParam() ? QColor(0x60, 0x60, 0x60) : QColor(0xB0, 0xB0, 0xB0));
    QApplication::setPalette(palette_);
  }

  void TearDown() override {
    QApplication::setStyle(original_style_);
    QApplication::setPalette(original_palette_);
  }

  static int ReadablePixelCount(const QImage &image, const QColor &background) {
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
      for (int x = 0; x < image.width(); ++x) {
        const QColor color = image.pixelColor(x, y);
        if (color.alpha() == 255 && ThemeTokens::ContrastRatio(color, background) >= 4.5F) ++count;
      }
    }
    return count;
  }

  QPalette palette_;
  QPalette original_palette_;
  QString original_style_;
};

}  // namespace

TEST_P(PlaylistHeaderPaletteTest, StylesheetKeepsHeaderLabelsAndIconsReadable) {

  QWidget window;
  QFrame header(&window);
  header.setObjectName(u"playlist_header"_s);
  QTabBar tabs(&header);
  QLabel summary(u"30 tracks"_s, &header);
  summary.setObjectName(u"playlist_summary"_s);
  StyleSheetLoader loader;
  loader.SetStyleSheet(&window, u":/style/strawberry.css"_s);
  header.ensurePolished();
  tabs.ensurePolished();
  summary.ensurePolished();

  const QColor background = header.palette().color(QPalette::Window);
  EXPECT_GE(ThemeTokens::ContrastRatio(summary.palette().color(QPalette::WindowText), background), 4.5F);

  // Draw the tab using its actual stylesheet in each state, checking the text against the composited background.
  const QList<QStyle::State> states = { QStyle::State_None, QStyle::State_MouseOver, QStyle::State_Selected };
  for (const QStyle::State state : states) {
    QStyleOptionTab option;
    option.initFrom(&tabs);
    option.rect = QRect(0, 0, 160, 32);
    option.state = QStyle::State_Enabled | QStyle::State_Active | state;
    option.shape = QTabBar::RoundedNorth;
    option.position = QStyleOptionTab::OnlyOneTab;
    option.text = u"Playlist"_s;
    QImage image(option.rect.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(background);
    QPainter painter(&image);
    tabs.style()->drawControl(QStyle::CE_TabBarTab, &option, &painter, &tabs);
    painter.end();
    const QColor tab_background = image.pixelColor(4, image.height() / 2);
    EXPECT_GT(ReadablePixelCount(image.copy(QRect(20, 4, 120, 24)), tab_background), 10) << "tab state " << static_cast<int>(state);
  }

  const QIcon icon = SymbolicIconEngine::Icon(u"symbolic-more"_s);
  EXPECT_GT(ReadablePixelCount(icon.pixmap(QSize(24, 24), 1.0).toImage(), background), 10);

}

TEST_P(PlaylistHeaderPaletteTest, StylesheetKeepsFilterTextAndPlaceholderReadable) {

  QWidget window;
  QFrame header(&window);
  header.setObjectName(u"playlist_header"_s);
  QLineEdit filter(&header);
  filter.setPlaceholderText(u"Filter playlist"_s);
  StyleSheetLoader loader;
  loader.SetStyleSheet(&window, u":/style/strawberry.css"_s);
  filter.ensurePolished();

  const QPalette field_palette = filter.palette();
  const QColor background = field_palette.color(QPalette::Base);
  EXPECT_EQ(palette_.color(QPalette::Base), background);
  EXPECT_GE(ThemeTokens::ContrastRatio(field_palette.color(QPalette::Text), background), 4.5F);
  EXPECT_GE(ThemeTokens::ContrastRatio(field_palette.color(QPalette::PlaceholderText), background), 4.5F);
  EXPECT_EQ(palette_.color(QPalette::Highlight), field_palette.color(QPalette::Highlight));
  EXPECT_EQ(palette_.color(QPalette::HighlightedText), field_palette.color(QPalette::HighlightedText));

}

INSTANTIATE_TEST_SUITE_P(LightAndDarkWindowsWithOppositeLists, PlaylistHeaderPaletteTest, ::testing::Bool());
