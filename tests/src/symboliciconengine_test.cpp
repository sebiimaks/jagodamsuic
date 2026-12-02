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
#include <QStringList>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QPainter>
#include <QColor>
#include <QRectF>

#include "core/iconloader.h"
#include "core/symboliciconengine.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Counts the pixels which are at least partly painted.
int PaintedPixels(const QImage &image) {

  int painted = 0;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      if (qAlpha(image.pixel(x, y)) > 0) ++painted;
    }
  }
  return painted;

}

QImage DrawIcon(const QString &name, const int size) {

  QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::transparent);
  QPainter painter(&image);
  SymbolicIconEngine::Draw(&painter, name, QRectF(0, 0, size, size), QColor(Qt::black));
  painter.end();
  return image;

}

}  // namespace

// Every icon parses and draws something, and only covers part of its square, a broken path draws nothing or fills everything.
TEST(SymbolicIconEngineTest, EveryIconDraws) {

  const QStringList names = SymbolicIconEngine::IconNames();
  ASSERT_GE(names.count(), 30);

  for (const QString &name : names) {
    const QImage image = DrawIcon(name, 48);
    const int painted = PaintedPixels(image);
    EXPECT_GT(painted, 20) << name.toStdString();
    EXPECT_LT(painted, 48 * 48 * 2 / 3) << name.toStdString();
  }

}

// The menu icon has three horizontal lines, so the middle of the line at y=12 is painted, and the gaps between the lines are not.
TEST(SymbolicIconEngineTest, DrawsAtTheRightPlace) {

  const QImage image = DrawIcon(u"symbolic-menu"_s, 24);
  EXPECT_GT(qAlpha(image.pixel(12, 12)), 128);
  EXPECT_EQ(0, qAlpha(image.pixel(12, 9)));
  EXPECT_EQ(0, qAlpha(image.pixel(12, 2)));

}

// The circle in the search icon is built from two SVG arcs, its left and right side at y=11 are painted.
TEST(SymbolicIconEngineTest, DrawsArcs) {

  const QImage image = DrawIcon(u"symbolic-search"_s, 24);
  EXPECT_GT(qAlpha(image.pixel(4, 11)), 128);
  EXPECT_GT(qAlpha(image.pixel(17, 11)), 128);
  EXPECT_EQ(0, qAlpha(image.pixel(11, 11)));

}

TEST(SymbolicIconEngineTest, IconLoaderUsesTheEngine) {

  const QIcon icon = IconLoader::Load(u"symbolic-play"_s);
  ASSERT_FALSE(icon.isNull());
  EXPECT_EQ(u"symbolic-play"_s, icon.name());

  const QPixmap pixmap = icon.pixmap(QSize(32, 32));
  EXPECT_EQ(QSizeF(32, 32), pixmap.deviceIndependentSize());
  EXPECT_GT(PaintedPixels(pixmap.toImage()), 20);

}

TEST(SymbolicIconEngineTest, UnknownIcons) {

  EXPECT_FALSE(SymbolicIconEngine::HasIcon(u"symbolic-does-not-exist"_s));
  EXPECT_FALSE(SymbolicIconEngine::HasIcon(u"media-playback-start"_s));

  QIcon icon(new SymbolicIconEngine(u"symbolic-does-not-exist"_s));
  EXPECT_TRUE(icon.isNull());

}
