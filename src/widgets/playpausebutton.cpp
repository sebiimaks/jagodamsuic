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

#include <QToolButton>
#include <QString>
#include <QIcon>
#include <QColor>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QRectF>
#include <QSize>
#include <QSizePolicy>
#include <QPaintEvent>
#include <QContextMenuEvent>
#include <QEnterEvent>
#include <QEvent>

#include "core/appearance.h"
#include "core/themetokens.h"
#include "core/symboliciconengine.h"
#include "playpausebutton.h"

PlayPauseButton::PlayPauseButton(QWidget *parent) : QToolButton(parent) {

  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  setIconSize(QSize(kDefaultIconSize, kDefaultIconSize));
  setAutoRaise(true);
  setPopupMode(QToolButton::DelayedPopup);

}

QSize PlayPauseButton::sizeHint() const {

  const int size = std::max(iconSize().width(), iconSize().height()) * 2;
  return QSize(size, size);

}

QSize PlayPauseButton::minimumSizeHint() const {

  return sizeHint();

}

void PlayPauseButton::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e)

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);

  const ThemeTokens tokens = ThemeTokens::FromPalette(palette(), Appearance::AccentColor());

  const qreal diameter = std::min(width(), height()) - 2.0;
  const QRectF circle((width() - diameter) / 2.0, (height() - diameter) / 2.0, diameter, diameter);

  QColor fill_color = isEnabled() ? tokens.accent : tokens.track;
  if (isEnabled() && isDown()) {
    fill_color = fill_color.darker(112);
  }
  else if (isEnabled() && underMouse()) {
    fill_color = fill_color.lighter(110);
  }

  p.setPen(Qt::NoPen);
  p.setBrush(fill_color);
  p.drawEllipse(circle);

  if (hasFocus()) {
    p.setPen(QPen(tokens.text, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(circle.adjusted(0.75, 0.75, -0.75, -0.75));
  }

  const qreal icon_size = std::min(static_cast<qreal>(std::max(iconSize().width(), iconSize().height())), diameter * 0.6);
  const QRectF icon_rect(circle.center().x() - icon_size / 2.0, circle.center().y() - icon_size / 2.0, icon_size, icon_size);
  const QColor icon_color = isEnabled() ? tokens.on_accent : tokens.text_muted;
  const QString icon_name = icon().name();
  if (SymbolicIconEngine::HasIcon(icon_name)) {
    SymbolicIconEngine::Draw(&p, icon_name, icon_rect, icon_color);
  }
  else {
    icon().paint(&p, icon_rect.toRect(), Qt::AlignCenter, isEnabled() ? QIcon::Normal : QIcon::Disabled);
  }

}

void PlayPauseButton::contextMenuEvent(QContextMenuEvent *e) {

  if (menu()) {
    menu()->exec(e->globalPos());
    return;
  }

  QToolButton::contextMenuEvent(e);

}

void PlayPauseButton::enterEvent(QEnterEvent *e) {

  QToolButton::enterEvent(e);
  update();

}

void PlayPauseButton::leaveEvent(QEvent *e) {

  QToolButton::leaveEvent(e);
  update();

}
