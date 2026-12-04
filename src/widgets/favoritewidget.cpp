/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2013, David Sansome <me@davidsansome.com>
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

#include <QtGlobal>
#include <QWidget>
#include <QSize>
#include <QMargins>
#include <QRect>
#include <QRectF>
#include <QPainter>
#include <QPaintEvent>
#include <QMouseEvent>

#include "core/appearance.h"
#include "core/themetokens.h"
#include "core/symboliciconengine.h"

#include "favoritewidget.h"

using namespace Qt::Literals::StringLiterals;

namespace {
// The size of the line icons next to the text of buttons, like the chevron of the collection switcher.
constexpr int kStarSize = 16;
}

FavoriteWidget::FavoriteWidget(const int tab_index, const bool favorite, QWidget *parent)
    : QWidget(parent),
      tab_index_(tab_index),
      favorite_(favorite) {}

void FavoriteWidget::SetFavorite(const bool favorite) {

  if (favorite_ != favorite) {
    favorite_ = favorite;
    update();
    Q_EMIT FavoriteStateChanged(tab_index_, favorite_);
  }

}

QSize FavoriteWidget::sizeHint() const {

  // The contents margins can hold the padding around the star, like in a tab.
  const QMargins margins = contentsMargins();
  return QSize(kStarSize + margins.left() + margins.right(), kStarSize + margins.top() + margins.bottom());

}

void FavoriteWidget::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e);

  // A line icon like the other icons of the main window, filled in the accent color for a favorite playlist.
  QPainter p(this);
  const ThemeTokens tokens = ThemeTokens::FromPalette(palette(), Appearance::AccentColor());
  const QRect contents_rect = contentsRect();
  const QRectF star_rect(contents_rect.left(), contents_rect.top() + (contents_rect.height() - kStarSize) / 2, kStarSize, kStarSize);
  if (favorite_) {
    SymbolicIconEngine::Draw(&p, u"symbolic-star-filled"_s, star_rect, tokens.accent_text);
  }
  else {
    SymbolicIconEngine::Draw(&p, u"symbolic-star"_s, star_rect, tokens.text_muted);
  }

}

void FavoriteWidget::mouseDoubleClickEvent(QMouseEvent *e) {

  Q_UNUSED(e)

  favorite_ = !favorite_;
  update();
  Q_EMIT FavoriteStateChanged(tab_index_, favorite_);

}
