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

#include <QWidget>
#include <QString>
#include <QStringList>
#include <QList>
#include <QAction>
#include <QMenu>
#include <QToolButton>
#include <QHBoxLayout>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QPixmap>
#include <QPainter>
#include <QPainterPath>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>

#include "core/appearance.h"
#include "core/themetokens.h"
#include "core/symboliciconengine.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "utilities/audioformatutils.h"
#include "nowplayingstrip.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kCoverRadius = 5;
constexpr int kTextSpacing = 10;
constexpr int kMinimumTextWidth = 80;
constexpr int kPreferredWidth = 380;
}  // namespace

NowPlayingStrip::NowPlayingStrip(QWidget *parent)
    : QWidget(parent),
      album_cover_choice_controller_(nullptr),
      menu_(new QMenu(this)),
      badge_(new QToolButton(this)),
      playing_(false),
      searching_cover_(false),
      format_badge_enabled_(true) {

  setAcceptDrops(true);

  // The cover and the texts are painted, the badge is a button at the right.
  QHBoxLayout *layout = new QHBoxLayout(this);
  layout->setContentsMargins(kCoverSize + kTextSpacing, 0, 0, 0);
  layout->setSpacing(0);
  layout->addStretch();
  layout->addWidget(badge_, 0, Qt::AlignVCenter);

  badge_->setObjectName(u"format_badge"_s);
  badge_->setAutoRaise(true);
  badge_->setToolButtonStyle(Qt::ToolButtonTextOnly);
  badge_->setFocusPolicy(Qt::TabFocus);
  QFont badge_font = badge_->font();
  badge_font.setWeight(QFont::DemiBold);
  if (badge_font.pointSizeF() > 0) {
    badge_font.setPointSizeF(badge_font.pointSizeF() * 0.85);
  }
  badge_->setFont(badge_font);
  badge_->hide();
  QObject::connect(badge_, &QToolButton::clicked, this, &NowPlayingStrip::FormatBadgeClicked);

}

NowPlayingStrip::~NowPlayingStrip() = default;

void NowPlayingStrip::Init(AlbumCoverChoiceController *album_cover_choice_controller) {

  album_cover_choice_controller_ = album_cover_choice_controller;

  const QList<QAction*> cover_actions = album_cover_choice_controller_->GetAllActions();
  menu_->addActions(cover_actions);
  menu_->addSeparator();
  menu_->addAction(album_cover_choice_controller_->search_cover_auto_action());

  QObject::connect(album_cover_choice_controller_, &AlbumCoverChoiceController::AutomaticCoverSearchDone, this, &NowPlayingStrip::AutomaticCoverSearchDone);

}

QSize NowPlayingStrip::sizeHint() const {

  // As high as the cover, or as the text when it needs more room, like with a large font.
  return QSize(kPreferredWidth, std::max(kCoverSize, TextHeight()));

}

QSize NowPlayingStrip::minimumSizeHint() const {

  return QSize(kCoverSize + kTextSpacing + kMinimumTextWidth, std::max(kCoverSize, TextHeight()));

}

QFont NowPlayingStrip::TitleFont() const {

  QFont title_font = font();
  title_font.setWeight(QFont::DemiBold);
  return title_font;

}

int NowPlayingStrip::TextHeight() const {

  return QFontMetrics(TitleFont()).height() + fontMetrics().height();

}

void NowPlayingStrip::SongChanged(const Song &song) {

  playing_ = true;
  song_ = song;

  title_text_ = song.PrettyTitle();
  QStringList subtitle;
  if (!song.artist().isEmpty()) subtitle << song.artist();
  if (!song.album().isEmpty()) subtitle << song.album();
  subtitle_text_ = subtitle.join(u" · "_s);

  UpdateBadge();
  update();

}

void NowPlayingStrip::Stopped() {

  playing_ = false;
  song_ = Song();
  title_text_.clear();
  subtitle_text_.clear();
  cover_image_ = QImage();
  cover_pixmap_ = QPixmap();

  UpdateBadge();
  update();

}

void NowPlayingStrip::AlbumCoverLoaded(const Song &song, const QImage &image) {

  if (!playing_ || song != song_) return;

  searching_cover_ = false;
  cover_image_ = image;
  UpdateCoverPixmap();
  update();

}

void NowPlayingStrip::SearchCoverInProgress() {

  searching_cover_ = true;
  update();

}

void NowPlayingStrip::AutomaticCoverSearchDone() {

  searching_cover_ = false;
  update();

}

void NowPlayingStrip::SetFormatBadgeEnabled(const bool enabled) {

  if (enabled == format_badge_enabled_) return;

  format_badge_enabled_ = enabled;
  UpdateBadge();
  update();

}

void NowPlayingStrip::UpdateBadge() {

  const QString text = playing_ && format_badge_enabled_ ? Utilities::AudioFormatShortText(song_) : QString();
  badge_->setText(text);
  const QString details = Utilities::AudioFormatLongText(song_);
  badge_->setToolTip(details.isEmpty() ? QString() : tr("%1. Click for the details of the song.").arg(details));
  badge_->setAccessibleName(details);
  badge_->setVisible(!text.isEmpty());

}

QRect NowPlayingStrip::CoverRect() const {

  return QRect(0, (height() - kCoverSize) / 2, kCoverSize, kCoverSize);

}

void NowPlayingStrip::UpdateCoverPixmap() {

  if (cover_image_.isNull()) {
    cover_pixmap_ = QPixmap();
    return;
  }

  const qreal device_pixel_ratio = devicePixelRatioF();
  const int pixel_size = qRound(kCoverSize * device_pixel_ratio);
  // The cover is square, the middle of a cover which isn't is used, so it isn't squeezed.
  const QImage scaled_image = cover_image_.scaled(pixel_size, pixel_size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
  cover_pixmap_ = QPixmap::fromImage(scaled_image.copy((scaled_image.width() - pixel_size) / 2, (scaled_image.height() - pixel_size) / 2, pixel_size, pixel_size));
  cover_pixmap_.setDevicePixelRatio(device_pixel_ratio);

}

void NowPlayingStrip::resizeEvent(QResizeEvent *e) {

  QWidget::resizeEvent(e);
  UpdateCoverPixmap();

}

void NowPlayingStrip::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e)

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  p.setRenderHint(QPainter::SmoothPixmapTransform);

  const ThemeTokens tokens = ThemeTokens::FromPalette(palette(), Appearance::AccentColor());

  // The cover, with rounded corners, or a placeholder while there is none.
  const QRect cover_rect = CoverRect();
  QPainterPath cover_path;
  cover_path.addRoundedRect(QRectF(cover_rect), kCoverRadius, kCoverRadius);
  if (!cover_pixmap_.isNull()) {
    p.save();
    p.setClipPath(cover_path);
    p.drawPixmap(cover_rect, cover_pixmap_);
    p.restore();
  }
  else {
    p.fillPath(cover_path, tokens.field);
    const QRectF icon_rect(QRectF(cover_rect).center().x() - 9.0, QRectF(cover_rect).center().y() - 9.0, 18.0, 18.0);
    SymbolicIconEngine::Draw(&p, searching_cover_ ? u"symbolic-search"_s : u"symbolic-now-playing"_s, icon_rect, tokens.text_muted);
  }

  // The title and below it the artist and the album, elided to the room left by the badge.
  const int text_left = cover_rect.right() + 1 + kTextSpacing;
  const int text_right = badge_->isVisible() ? badge_->geometry().left() - kTextSpacing : width();
  const int text_width = text_right - text_left;
  if (text_width <= 0 || title_text_.isEmpty()) return;

  const QFont title_font = TitleFont();
  const QFontMetrics title_metrics(title_font);
  const QFontMetrics subtitle_metrics(font());
  const int text_height = title_metrics.height() + (subtitle_text_.isEmpty() ? 0 : subtitle_metrics.height());
  int y = (height() - text_height) / 2;

  p.setFont(title_font);
  p.setPen(tokens.text);
  p.drawText(QRect(text_left, y, text_width, title_metrics.height()), Qt::AlignLeft | Qt::AlignVCenter, title_metrics.elidedText(title_text_, Qt::ElideRight, text_width));
  y += title_metrics.height();

  if (!subtitle_text_.isEmpty()) {
    p.setFont(font());
    p.setPen(tokens.text_secondary);
    p.drawText(QRect(text_left, y, text_width, subtitle_metrics.height()), Qt::AlignLeft | Qt::AlignVCenter, subtitle_metrics.elidedText(subtitle_text_, Qt::ElideRight, text_width));
  }

}

void NowPlayingStrip::contextMenuEvent(QContextMenuEvent *e) {

  if (album_cover_choice_controller_ && !menu_->isEmpty()) {
    menu_->popup(e->globalPos());
  }

}

void NowPlayingStrip::mouseDoubleClickEvent(QMouseEvent *e) {

  // Like Show fullsize in the context menu.
  if (e->button() == Qt::LeftButton && album_cover_choice_controller_ && song_.is_valid()) {
    album_cover_choice_controller_->ShowCover(song_, cover_image_);
  }

}

void NowPlayingStrip::dragEnterEvent(QDragEnterEvent *e) {

  if (album_cover_choice_controller_ && song_.is_valid() && AlbumCoverChoiceController::CanAcceptDrag(e)) {
    e->acceptProposedAction();
  }

  QWidget::dragEnterEvent(e);

}

void NowPlayingStrip::dropEvent(QDropEvent *e) {

  if (album_cover_choice_controller_ && song_.is_valid()) {
    album_cover_choice_controller_->SaveCover(&song_, e);
  }

  QWidget::dropEvent(e);

}
