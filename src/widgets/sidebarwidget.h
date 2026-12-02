/*
 * Strawberry Music Player
 * Copyright 2018, Vikram Ambrose <ambroseworks@gmail.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef SIDEBARWIDGET_H
#define SIDEBARWIDGET_H

#include "config.h"

#include <QWidget>
#include <QHash>
#include <QString>
#include <QIcon>

class QLabel;
class QToolButton;
class QStackedWidget;
class QVBoxLayout;
class FancyTabData;
class NavigationRail;

// The sidebar of the main window: a navigation rail of icons, and a drawer next to it with the page of the current tab.
// Clicking the current tab again asks to hide the drawer, so only the rail is left.
// It has the functions MainWindow used with the sidebar with tabs it replaced, and the same settings for the order of the tabs.
class SidebarWidget : public QWidget {
  Q_OBJECT

 public:
  explicit SidebarWidget(QWidget *parent = nullptr);
  ~SidebarWidget() override;

  enum class TabGroup {
    Library,
    Streaming
  };

  static const char *kCurrentTab;

  void AddTab(QWidget *widget_view, const QString &name, const QIcon &icon, const QString &label, const TabGroup group = TabGroup::Library);
  bool EnableTab(QWidget *widget_view);
  bool DisableTab(QWidget *widget_view);
  // Hides a tab without removing it, so it keeps its place in the rail and in the saved order.
  void SetTabVisible(QWidget *widget_view, const bool visible);
  int IndexOfTab(QWidget *widget_view) const;

  int count() const;
  int currentIndex() const;
  void setCurrentIndex(int index);

  // A small count on the icon of the tab, like the number of queued tracks, 0 hides it.
  void SetBadge(QWidget *widget_view, const int badge_count);

  // A button at the bottom of the rail, like the one for the settings.
  QToolButton *AddRailButton(const QIcon &icon, const QString &text);

  void LoadSettings(const QString &settings_group);
  void SaveSettings(const QString &settings_group);
  void ReloadSettings();

  void SetDrawerVisible(const bool visible);
  bool drawer_visible() const { return drawer_visible_; }
  // The width with the drawer from before it was hidden, to open it again at that width.
  int expanded_width() const { return expanded_width_; }
  void set_expanded_width(const int width) { expanded_width_ = width; }

  NavigationRail *rail() const { return rail_; }

 Q_SIGNALS:
  void CurrentTabChanged(const int index);
  // The current tab was clicked, or another tab while the drawer is hidden, so the drawer should be hidden or shown.
  void DrawerToggleRequested(const bool visible);

 private Q_SLOTS:
  void RailCurrentChanged(const int index);
  void RailTabClicked(const int index);

 private:
  int InsertTab(const int preferred_index, FancyTabData *tab);

  NavigationRail *rail_;
  QWidget *rail_column_;
  QVBoxLayout *rail_buttons_layout_;
  QWidget *drawer_;
  QVBoxLayout *drawer_layout_;
  QLabel *title_;
  QToolButton *button_hide_;
  QStackedWidget *stack_;
  bool drawer_visible_;
  int expanded_width_;

  QHash<QWidget*, FancyTabData*> tabs_;
  QHash<QWidget*, TabGroup> groups_;
};

#endif  // SIDEBARWIDGET_H
