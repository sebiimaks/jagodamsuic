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

#ifndef PLAYPAUSEBUTTON_H
#define PLAYPAUSEBUTTON_H

#include "config.h"

#include <QToolButton>
#include <QSize>

class QPaintEvent;
class QContextMenuEvent;
class QEnterEvent;
class QEvent;

// The play and pause button of the playing bar: a circle in the accent color with the icon of its action in a color readable on the accent.
// The icon of the action can't have that color itself, since the action is in the menus too.
// The menu of the button, stop and stop after this track, opens on a right click or a long press.
// The circle is twice as large as the icon, so it follows the size of the play control buttons from the settings.
class PlayPauseButton : public QToolButton {
  Q_OBJECT

 public:
  explicit PlayPauseButton(QWidget *parent = nullptr);

  static constexpr int kDefaultIconSize = 18;

  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

 protected:
  void paintEvent(QPaintEvent *e) override;
  void contextMenuEvent(QContextMenuEvent *e) override;
  void enterEvent(QEnterEvent *e) override;
  void leaveEvent(QEvent *e) override;
};

#endif  // PLAYPAUSEBUTTON_H
