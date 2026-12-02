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

#ifndef SYMBOLICICONENGINE_H
#define SYMBOLICICONENGINE_H

#include "config.h"

#include <QIconEngine>
#include <QIcon>
#include <QString>
#include <QStringList>
#include <QSize>
#include <QPixmap>

class QPainter;
class QRect;
class QRectF;
class QColor;

// Draws the line icons of the main window with QPainterPath, so they're sharp at any size and use the text color of the palette.
// They're drawn in code, so they don't need Qt SVG, which isn't a dependency of the Debian package.
class SymbolicIconEngine : public QIconEngine {
 public:
  // Toggle icons are for checkable buttons like shuffle and repeat: muted while off, in the accent color while on.
  // Accent icons are always in the accent color, like the icon of the playing playlist on its tab.
  enum class Style {
    Normal,
    Toggle,
    Accent
  };

  explicit SymbolicIconEngine(const QString &name, const Style style = Style::Normal);

  static QIcon Icon(const QString &name, const Style style = Style::Normal);

  // The icons drawn by this engine, their names start with "symbolic-".
  static QStringList IconNames();
  static bool HasIcon(const QString &name);

  // Draws the icon in the given color, for widgets choosing the icon color themselves.
  static void Draw(QPainter *painter, const QString &name, const QRectF &rect, const QColor &color);

  void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override;
  QSize actualSize(const QSize &size, QIcon::Mode mode, QIcon::State state) override;
  QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override;
  QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override;
  QString key() const override;
  QIconEngine *clone() const override;
  QString iconName() override;
  bool isNull() override;

 private:
  QString name_;
  Style style_;
};

#endif  // SYMBOLICICONENGINE_H
