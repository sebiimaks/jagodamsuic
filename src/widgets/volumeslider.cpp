/***************************************************************************
                        volumeslider.cpp
                        -------------------
   begin                : Dec 15 2003
   copyright            : (C) 2003 by Mark Kretschmann
   email                : markey@web.de
   copyright            : (C) 2005 by Gábor Lehel
   email                : illissius@gmail.com
   copyright            : (C) 2018-2026 by Jonas Kvinge
   email                : jonas@jkvinge.net
***************************************************************************/

/***************************************************************************
*                                                                         *
*   This program is free software; you can redistribute it and/or modify  *
*   it under the terms of the GNU General Public License as published by  *
*   the Free Software Foundation; either version 2 of the License, or     *
*   (at your option) any later version.                                   *
*                                                                         *
***************************************************************************/

#include <algorithm>

#include <QSlider>
#include <QHash>
#include <QString>
#include <QPalette>
#include <QPainter>
#include <QPointF>
#include <QRectF>
#include <QMenu>
#include <QStyle>
#include <QTimer>
#include <QAction>
#include <QEnterEvent>
#include <QPaintEvent>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QWheelEvent>

#include "core/appearance.h"
#include "core/themetokens.h"
#include "volumeslider.h"

using namespace Qt::Literals::StringLiterals;

namespace {
// The slider is a thin track with a round handle that fades in while the mouse is over it.
constexpr qreal kTrackHeight = 4.0;
constexpr int kHandleRadius = 6;
constexpr int kMinimumWidth = 64;
constexpr int kMinimumHeight = 18;
}  // namespace

VolumeSlider::VolumeSlider(QWidget *parent, const uint max)
    : SliderSlider(Qt::Horizontal, parent, static_cast<int>(max)),
      wheel_accumulator_(0),
      muted_(false),
      anim_enter_(false),
      anim_count_(0),
      timer_anim_(new QTimer(this)) {

  setFocusPolicy(Qt::NoFocus);
  setMinimumSize(kMinimumWidth, kMinimumHeight);
  setAccessibleName(tr("Volume"));

  QObject::connect(timer_anim_, &QTimer::timeout, this, &VolumeSlider::slotAnimTimer);
  QObject::connect(this, &QSlider::valueChanged, this, [this]() { UpdateToolTip(); });

  UpdateToolTip();

}

void VolumeSlider::SetEnabled(const bool enabled) {
  QSlider::setEnabled(enabled);
  QSlider::setVisible(enabled);
}

void VolumeSlider::SetMuted(const bool muted) {

  if (muted == muted_) return;
  muted_ = muted;
  UpdateToolTip();
  update();

}

void VolumeSlider::HandleWheel(const int delta) {

  const int scroll_state = wheel_accumulator_ + delta;
  const int steps = scroll_state / WHEEL_ROTATION_PER_STEP;
  wheel_accumulator_ = scroll_state % WHEEL_ROTATION_PER_STEP;

  if (steps != 0) {
    wheeling_ = true;

    QSlider::setValue(SliderSlider::value() + steps);
    Q_EMIT SliderReleased(value());

    wheeling_ = false;
  }

}

void VolumeSlider::UpdateToolTip() {

  setToolTip(muted_ ? tr("Muted") : tr("Volume %1%").arg(value()));

}

void VolumeSlider::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e)

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(Qt::NoPen);

  const ThemeTokens tokens = ThemeTokens::FromPalette(palette(), Appearance::AccentColor());

  // The fill and the handle both end at the same position in the track.
  const int track_left = trackLeft();
  const int track_right = trackRight();
  const qreal center_y = height() / 2.0;
  const int offset = track_left + static_cast<int>(static_cast<double>((track_right - track_left) * value()) / qMax(1, maximum()));

  const QRectF track_rect(track_left, center_y - kTrackHeight / 2.0, track_right - track_left, kTrackHeight);
  p.setBrush(tokens.track);
  p.drawRoundedRect(track_rect, kTrackHeight / 2.0, kTrackHeight / 2.0);

  // The fill is left out while muted, so the slider reads as silent while the volume is kept.
  if (!muted_ && offset > track_left) {
    p.setBrush(isEnabled() ? tokens.text_secondary : tokens.text_muted);
    p.drawRoundedRect(QRectF(track_left, track_rect.top(), offset - track_left, kTrackHeight), kTrackHeight / 2.0, kTrackHeight / 2.0);
  }

  if (anim_count_ > 0) {
    p.setOpacity(static_cast<qreal>(anim_count_) / (ANIM_MAX - 1));
    p.setBrush(tokens.text);
    p.drawEllipse(QPointF(offset, center_y), kHandleRadius, kHandleRadius);
  }

}

int VolumeSlider::trackLeft() const {

  return kHandleRadius + 1;

}

int VolumeSlider::trackRight() const {

  return std::max(trackLeft() + 1, width() - kHandleRadius - 1);

}

void VolumeSlider::slotAnimTimer() {

  if (anim_enter_) {
    ++anim_count_;
    update();
    if (anim_count_ == ANIM_MAX - 1) timer_anim_->stop();
  }
  else {
    --anim_count_;
    update();
    if (anim_count_ == 0) timer_anim_->stop();
  }

}

void VolumeSlider::changeEvent(QEvent *e) {

  if (e->type() == QEvent::PaletteChange) {
    update();
  }

  SliderSlider::changeEvent(e);

}

void VolumeSlider::enterEvent(QEnterEvent *e) {

  Q_UNUSED(e)

  anim_enter_ = true;
  anim_count_ = 0;

  timer_anim_->start(ANIM_INTERVAL);

}

void VolumeSlider::leaveEvent(QEvent *e) {

  Q_UNUSED(e)

  // This can happen if you enter and leave the widget quickly
  if (anim_count_ == 0) anim_count_ = 1;

  anim_enter_ = false;
  timer_anim_->start(ANIM_INTERVAL);

}

void VolumeSlider::contextMenuEvent(QContextMenuEvent *e) {

  QHash<QAction*, int> values;
  QMenu menu;
  menu.setTitle(u"Volume"_s);
  values[menu.addAction(u"100%"_s)] = 100;
  values[menu.addAction(u"80%"_s)] = 80;
  values[menu.addAction(u"60%"_s)] = 60;
  values[menu.addAction(u"40%"_s)] = 40;
  values[menu.addAction(u"20%"_s)] = 20;
  values[menu.addAction(u"0%"_s)] = 0;

  QAction *ret = menu.exec(mapToGlobal(e->pos()));
  if (ret) {
    QSlider::setValue(values[ret]);
    Q_EMIT SliderReleased(values[ret]);
  }

}

void VolumeSlider::slideEvent(QMouseEvent *e) {

  // The position is mapped to the same track as the handle is drawn on, so the handle follows the mouse.
  const int track_left = trackLeft();
  QSlider::setValue(QStyle::sliderValueFromPosition(minimum(), maximum(), e->pos().x() - track_left, trackRight() - track_left));

}

void VolumeSlider::mousePressEvent(QMouseEvent *e) {

  if (e->button() != Qt::RightButton) {
    SliderSlider::mousePressEvent(e);
    slideEvent(e);
  }

}

void VolumeSlider::wheelEvent(QWheelEvent *e) {
  HandleWheel(e->angleDelta().y());
}
