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

#ifndef NAVIGATIONRAIL_H
#define NAVIGATIONRAIL_H

#include "config.h"

#include <QTabBar>
#include <QHash>
#include <QSize>
#include <QRect>

class QPaintEvent;
class QMouseEvent;
class QEvent;
class FancyTabData;

// The narrow column of icon-only tabs at the left of the main window.
// The active tab gets an accent pill and a bar at the edge of the rail, and the label is shown as the tooltip.
class NavigationRail : public QTabBar {
  Q_OBJECT

 public:
  explicit NavigationRail(QWidget *parent = nullptr);

  static constexpr int kWidth = 52;
  static constexpr int kButtonSize = 40;
  static constexpr int kTabHeight = 44;
  static constexpr int kIconSize = 20;
  // The space for the line between the tabs of the collection and the streaming services.
  static constexpr int kDividerSpace = 13;

  FancyTabData *tab_data(const int index) const;

  // A small count on the icon, like the number of queued tracks, 0 hides it.
  void SetBadge(FancyTabData *tab, const int badge_count);
  int badge(FancyTabData *tab) const { return badges_.value(tab, 0); }

  // The tabs of the streaming services form a second group, separated from the first by a line.
  void SetSecondGroup(FancyTabData *tab, const bool second_group);

  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

  // The rounded square around the icon of the tab.
  QRect ButtonRect(const int index) const;

 protected:
  QSize tabSizeHint(const int index) const override;
  QSize minimumTabSizeHint(const int index) const override;
  void paintEvent(QPaintEvent *e) override;
  void mouseMoveEvent(QMouseEvent *e) override;
  void leaveEvent(QEvent *e) override;

 private:
  bool StartsSecondGroup(const int index) const;

  QHash<FancyTabData*, int> badges_;
  QHash<FancyTabData*, bool> second_group_;
  int hover_index_;
};

#endif  // NAVIGATIONRAIL_H
