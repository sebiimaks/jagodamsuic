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
#include <QApplication>
#include <QEvent>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QStyle>

#include "core/appearance.h"
#include "core/themetokens.h"
#include "core/symboliciconengine.h"
#include "headerdropdown.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kHeight = 32;
constexpr int kPadding = 8;
constexpr int kSpacing = 4;
constexpr int kChevronSize = 16;
constexpr qreal kRadius = 8.0;
// The box is half again as wide as the name with the chevron, so it reads as a dropdown and a name has room.
constexpr qreal kWidthFactor = 1.5;

// The name is shown like the title in the header of the drawer.
QFont TitleFont(const QFont &font) {

  QFont title_font = font;
  title_font.setWeight(QFont::DemiBold);
  return title_font;

}

}  // namespace

HeaderDropdown::HeaderDropdown(QWidget *parent) : QToolButton(parent) {

  setFont(QApplication::font("QLabel"));
  setAttribute(Qt::WA_Hover);
  setAutoRaise(true);
  setPopupMode(QToolButton::InstantPopup);
  setToolButtonStyle(Qt::ToolButtonTextOnly);
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

}

void HeaderDropdown::SetLabel(const QString &label) {

  label_ = label;
  QString button_text = label;
  setText(button_text.replace(u'&', u"&&"_s));
  updateGeometry();
  update();

}

void HeaderDropdown::SetWidthLabels(const QStringList &labels) {

  width_labels_ = labels;
  updateGeometry();

}

QSize HeaderDropdown::sizeHint() const {

  const QFontMetricsF metrics(TitleFont(font()));
  qreal label_width = metrics.horizontalAdvance(label_);
  for (const QString &label : width_labels_) label_width = std::max(label_width, metrics.horizontalAdvance(label));
  const qreal content_width = kPadding + std::ceil(label_width) + kSpacing + kChevronSize + kPadding;
  return QSize(static_cast<int>(std::ceil(content_width * kWidthFactor)), std::max(kHeight, static_cast<int>(std::ceil(metrics.height())) + kPadding));

}

QSize HeaderDropdown::minimumSizeHint() const {

  // A long name is elided.
  const QFontMetrics metrics(TitleFont(font()));
  return QSize(kPadding + metrics.horizontalAdvance(QChar(0x2026)) + kSpacing + kChevronSize + kPadding, std::max(kHeight, metrics.height() + kPadding));

}

void HeaderDropdown::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e)

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);

  const ThemeTokens tokens = ThemeTokens::FromPalette(palette(), Appearance::AccentColor());

  p.setPen(Qt::NoPen);
  if (isDown() || (menu() && menu()->isVisible())) {
    p.setBrush(tokens.press);
    p.drawRoundedRect(QRectF(rect()), kRadius, kRadius);
  }
  else if (underMouse() && isEnabled()) {
    p.setBrush(tokens.hover);
    p.drawRoundedRect(QRectF(rect()), kRadius, kRadius);
  }

  // The name is at the start of the box and the chevron at its end.
  // The width of the name is compared in fractional pixels, so a name which just fits isn't elided.
  const QFont title_font = TitleFont(font());
  const QFontMetricsF metrics(title_font);
  const QString name = label_;
  const int text_width = std::max(0, width() - kPadding - kSpacing - kChevronSize - kPadding);
  const QString text = metrics.horizontalAdvance(name) <= text_width ? name : metrics.elidedText(name, Qt::ElideRight, text_width);
  const QRect text_rect = QStyle::visualRect(layoutDirection(), rect(), QRect(kPadding, 0, text_width, height()));
  const QRect chevron_rect = QStyle::visualRect(layoutDirection(), rect(), QRect(width() - kPadding - kChevronSize, (height() - kChevronSize) / 2, kChevronSize, kChevronSize));

  p.setFont(title_font);
  p.setPen(isEnabled() ? tokens.text : tokens.text_muted);
  p.drawText(text_rect, Qt::AlignLeft | Qt::AlignVCenter, text);
  SymbolicIconEngine::Draw(&p, u"symbolic-chevron-down"_s, QRectF(chevron_rect), isEnabled() ? tokens.text_secondary : tokens.text_muted);

  // Only the keyboard focuses the button, like the buttons of the rail.
  if (hasFocus()) {
    p.setPen(QPen(tokens.accent, 2.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0), kRadius - 1.0, kRadius - 1.0);
  }

}

void HeaderDropdown::changeEvent(QEvent *e) {

  QToolButton::changeEvent(e);

  if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange) {
    updateGeometry();
  }

}
