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

#include <QGuiApplication>
#include <QTabBar>
#include <QString>
#include <QIcon>
#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPen>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QList>
#include <QToolButton>
#include <QVariant>
#include <QPaintEvent>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QEvent>

#include "core/appearance.h"
#include "core/themetokens.h"
#include "core/symboliciconengine.h"
#include "fancytabdata.h"
#include "navigationrail.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr qreal kButtonRadius = 11.0;
constexpr int kIndicatorWidth = 3;
constexpr int kIndicatorHeight = 18;
constexpr int kDividerWidth = 22;
constexpr int kBadgeHeight = 16;
}  // namespace

NavigationRail::NavigationRail(QWidget *parent)
    : QTabBar(parent),
      hover_index_(-1),
      tab_sizes_outdated_(false) {

  setShape(QTabBar::RoundedWest);
  setDrawBase(false);
  setExpanding(false);
  setMovable(true);
  setUsesScrollButtons(true);
  setElideMode(Qt::ElideNone);
  setMouseTracking(true);
  setFocusPolicy(Qt::TabFocus);
  setFixedWidth(kWidth);
  setAccessibleName(tr("Sources"));

  // The scroll buttons of the tab bar are for the mouse, the keys select the tabs and scroll to them, so they don't take the focus.
  const QList<QToolButton*> scroll_buttons = findChildren<QToolButton*>(Qt::FindDirectChildrenOnly);
  for (QToolButton *scroll_button : scroll_buttons) {
    scroll_button->setFocusPolicy(Qt::NoFocus);
  }

  QObject::connect(this, &QTabBar::tabMoved, this, &NavigationRail::TabMoved);
  QObject::connect(this, &QTabBar::tabBarClicked, this, &NavigationRail::TabActivated);

}

FancyTabData *NavigationRail::tab_data(const int index) const {

  return index >= 0 && index < count() ? tabData(index).value<FancyTabData*>() : nullptr;

}

void NavigationRail::SetBadge(FancyTabData *tab, const int badge_count) {

  if (badges_.value(tab, 0) == badge_count) return;
  badges_.insert(tab, badge_count);
  update();

}

void NavigationRail::SetSecondGroup(FancyTabData *tab, const bool second_group) {

  second_group_.insert(tab, second_group);
  UpdateTabSizes();
  updateGeometry();
  update();

}

void NavigationRail::RemoveTab(FancyTabData *tab) {

  for (int index = 0; index < count(); ++index) {
    if (tab_data(index) == tab) {
      removeTab(index);
      break;
    }
  }
  badges_.remove(tab);
  second_group_.remove(tab);
  hover_index_ = -1;
  UpdateTabSizes();
  updateGeometry();
  update();

}

bool NavigationRail::StartsSecondGroup(const int index) const {

  if (!second_group_.value(tab_data(index), false)) return false;

  // The tab before it which is shown decides, hidden tabs don't count.
  for (int previous_index = index - 1; previous_index >= 0; --previous_index) {
    if (isTabVisible(previous_index)) {
      return !second_group_.value(tab_data(previous_index), false);
    }
  }

  return false;

}

void NavigationRail::TabMoved() {

  // While a tab is dragged, QTabBar moves the other tabs out of its way, they're laid out again when it's dropped.
  if (QGuiApplication::mouseButtons() & Qt::LeftButton) {
    tab_sizes_outdated_ = true;
    return;
  }

  UpdateTabSizes();

}

void NavigationRail::UpdateTabSizes() {

  tab_sizes_outdated_ = false;

  for (int index = 0; index < count(); ++index) {
    if (isTabVisible(index) && tabRect(index).height() != tabSizeHint(index).height()) {
      // QTabBar lays out the tabs again after the icon size is set, it has no other function for it.
      setIconSize(iconSize());
      update();
      return;
    }
  }

}

QSize NavigationRail::tabSizeHint(const int index) const {

  return QSize(kWidth, kTabHeight + (StartsSecondGroup(index) ? kDividerSpace : 0));

}

QSize NavigationRail::minimumTabSizeHint(const int index) const {

  return tabSizeHint(index);

}

QSize NavigationRail::sizeHint() const {

  int total_height = 0;
  for (int i = 0; i < count(); ++i) {
    if (isTabVisible(i)) {
      total_height += tabSizeHint(i).height();
    }
  }
  return QSize(kWidth, total_height);

}

QSize NavigationRail::minimumSizeHint() const {

  // With little room the tab bar shows scroll buttons, so it doesn't need the height of all tabs.
  return QSize(kWidth, std::min(sizeHint().height(), kTabHeight * 3));

}

QRect NavigationRail::ButtonRect(const int index) const {

  const QRect tab_rect = tabRect(index);
  const int top = tab_rect.top() + (StartsSecondGroup(index) ? kDividerSpace : 0) + (kTabHeight - kButtonSize) / 2;
  return QRect(tab_rect.left() + (tab_rect.width() - kButtonSize) / 2, top, kButtonSize, kButtonSize);

}

void NavigationRail::paintEvent(QPaintEvent *e) {

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);

  const ThemeTokens tokens = ThemeTokens::FromPalette(palette(), Appearance::AccentColor());

  p.fillRect(rect(), tokens.rail);

  for (int index = 0; index < count(); ++index) {
    const QRect tab_rect = tabRect(index);
    if (!tab_rect.intersects(e->rect())) continue;

    if (StartsSecondGroup(index)) {
      p.fillRect(QRect(tab_rect.left() + (tab_rect.width() - kDividerWidth) / 2, tab_rect.top() + kDividerSpace / 2, kDividerWidth, 1), tokens.line);
    }

    const QRect button = ButtonRect(index);
    const bool selected = index == currentIndex();
    const bool enabled = isTabEnabled(index);
    QColor icon_color = tokens.text_secondary;

    p.setPen(Qt::NoPen);
    if (selected) {
      p.setBrush(tokens.accent_soft);
      p.drawRoundedRect(QRectF(button), kButtonRadius, kButtonRadius);
      // The bar at the edge of the rail.
      p.setBrush(tokens.accent);
      p.drawRoundedRect(QRectF(tab_rect.left(), button.center().y() - kIndicatorHeight / 2.0 + 1.0, kIndicatorWidth, kIndicatorHeight), 1.5, 1.5);
      icon_color = tokens.accent_text;
      if (hasFocus()) {
        p.setPen(QPen(tokens.accent, 2.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(button).adjusted(1.0, 1.0, -1.0, -1.0), kButtonRadius - 1.0, kButtonRadius - 1.0);
        p.setPen(Qt::NoPen);
      }
    }
    else if (index == hover_index_ && enabled) {
      p.setBrush(tokens.hover);
      p.drawRoundedRect(QRectF(button), kButtonRadius, kButtonRadius);
      icon_color = tokens.text;
    }
    if (!enabled) {
      icon_color = tokens.text_muted;
    }

    // The line icons are drawn in the color of the state, other icons, like the logos of the streaming services, as they are.
    FancyTabData *tab = tab_data(index);
    const QIcon icon = tab ? tab->icon() : tabIcon(index);
    const QRectF icon_rect(button.left() + (kButtonSize - kIconSize) / 2.0, button.top() + (kButtonSize - kIconSize) / 2.0, kIconSize, kIconSize);
    if (SymbolicIconEngine::HasIcon(icon.name())) {
      SymbolicIconEngine::Draw(&p, icon.name(), icon_rect, icon_color);
    }
    else {
      icon.paint(&p, icon_rect.toRect(), Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
    }

    const int badge_count = tab ? badges_.value(tab, 0) : 0;
    if (badge_count > 0) {
      const QString text = badge_count > 99 ? u"99+"_s : QString::number(badge_count);
      QFont badge_font = font();
      badge_font.setPixelSize(10);
      badge_font.setBold(true);
      const int badge_width = std::max(kBadgeHeight, QFontMetrics(badge_font).horizontalAdvance(text) + 8);
      const QRectF badge_rect(button.right() + 4 - badge_width, button.top() + 2, badge_width, kBadgeHeight);
      // A ring in the rail color separates the badge from the icon below it.
      p.setPen(QPen(tokens.rail, 2.0));
      p.setBrush(tokens.accent);
      p.drawRoundedRect(badge_rect, kBadgeHeight / 2.0, kBadgeHeight / 2.0);
      p.setFont(badge_font);
      p.setPen(tokens.on_accent);
      p.drawText(badge_rect, Qt::AlignCenter, text);
      p.setPen(Qt::NoPen);
    }
  }

  // The border to the drawer.
  p.fillRect(QRect(width() - 1, 0, 1, height()), tokens.line);

}

void NavigationRail::mouseMoveEvent(QMouseEvent *e) {

  const int index = tabAt(e->position().toPoint());
  if (index != hover_index_) {
    hover_index_ = index;
    update();
  }
  QTabBar::mouseMoveEvent(e);

}

void NavigationRail::mouseReleaseEvent(QMouseEvent *e) {

  QTabBar::mouseReleaseEvent(e);

  if (tab_sizes_outdated_) {
    UpdateTabSizes();
  }

}

void NavigationRail::leaveEvent(QEvent *e) {

  hover_index_ = -1;
  update();
  QTabBar::leaveEvent(e);

}

void NavigationRail::keyPressEvent(QKeyEvent *e) {

  switch (e->key()) {
    case Qt::Key_Up:
    case Qt::Key_Down: {
      const int direction = e->key() == Qt::Key_Up ? -1 : 1;
      const int first_index = currentIndex() < 0 ? (direction > 0 ? 0 : count() - 1) : currentIndex() + direction;
      for (int index = first_index; index >= 0 && index < count(); index += direction) {
        if (isTabVisible(index) && isTabEnabled(index)) {
          setCurrentIndex(index);
          break;
        }
      }
      e->accept();
      return;
    }

    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
      if (!e->isAutoRepeat() && currentIndex() >= 0 && isTabVisible(currentIndex()) && isTabEnabled(currentIndex())) {
        Q_EMIT TabActivated(currentIndex());
      }
      e->accept();
      return;

    default:
      QTabBar::keyPressEvent(e);
      break;
  }

}
