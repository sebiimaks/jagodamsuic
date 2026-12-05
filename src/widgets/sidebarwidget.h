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
#include <QSet>
#include <QPointer>
#include <QString>
#include <QIcon>

class QLabel;
class QToolButton;
class QStackedWidget;
class QHBoxLayout;
class QVBoxLayout;
class QEvent;
class QShowEvent;
class QResizeEvent;
class FancyTabData;
class NavigationRail;

// The sidebar of the main window: a navigation rail of icons, and a drawer next to it with the page of the current tab.
// Clicking or activating the current tab again asks to hide the drawer, so only the rail is left.
// In a narrow window the drawer floats over the playlist next to the rail, so the playlist keeps its width.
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
  // The drawer floats in windows narrower than this.
  static constexpr int kFloatingDrawerWindowWidth = 980;

  void AddTab(QWidget *widget_view, const QString &name, const QIcon &icon, const QString &label, const TabGroup group = TabGroup::Library);
  bool EnableTab(QWidget *widget_view);
  bool DisableTab(QWidget *widget_view);
  // Removes a tab permanently. The detached view and its header remain owned by the caller.
  bool RemoveTab(QWidget *widget_view);
  // Hides a tab without removing it, so it keeps its place in the rail and in the saved order.
  void SetTabVisible(QWidget *widget_view, const bool visible);
  int IndexOfTab(QWidget *widget_view) const;

  int count() const;
  int currentIndex() const;
  void setCurrentIndex(int index);

  // A small count on the icon of the tab, like the number of queued tracks, 0 hides it.
  void SetBadge(QWidget *widget_view, const int badge_count);

  // Shows the widget in the header of the drawer instead of the title while the tab of the view is the current tab, like the collection to show for the collection view.
  void SetHeaderWidget(QWidget *widget_view, QWidget *header_widget);

  // A button at the bottom of the rail, like the one for the settings.
  QToolButton *AddRailButton(const QIcon &icon, const QString &text);

  void LoadSettings(const QString &settings_group);
  void SaveSettings(const QString &settings_group);
  void ReloadSettings();

  void SetDrawerVisible(const bool visible);
  bool drawer_visible() const { return drawer_visible_; }
  bool drawer_floating() const { return drawer_floating_; }
  // The width with the drawer from before it was hidden, to open it again at that width.
  int expanded_width() const { return expanded_width_; }
  void set_expanded_width(const int width) { expanded_width_ = width; }

  NavigationRail *rail() const { return rail_; }

 Q_SIGNALS:
  void CurrentTabChanged(const int index);
  // A tab was activated, so the drawer should be hidden or shown.
  // A floating drawer also asks to be hidden on a click next to it.
  void DrawerToggleRequested(const bool visible);
  // The drawer started or stopped floating over the playlist, it's hidden then.
  void DrawerFloatingChanged(const bool floating);

 protected:
  void showEvent(QShowEvent *e) override;
  void resizeEvent(QResizeEvent *e) override;
  bool eventFilter(QObject *object, QEvent *event) override;

 private Q_SLOTS:
  void RailCurrentChanged(const int index);
  void RailTabActivated(const int index);

 private:
  int InsertTab(const int preferred_index, FancyTabData *tab);
  // The views of the pages can be created before the sidebar, like in the main window, then they come first in the focus chain of the window.
  // They're moved after the header of the drawer, so the keyboard focus goes from the rail to the drawer, then to the rest of the window.
  void MovePageInFocusChain(QWidget *page);
  // Shows the header widget of the view, or the title when it has none.
  void UpdateHeader(QWidget *widget_view);
  void UpdateDrawerFloating();
  void SetDrawerFloating(const bool floating);
  void UpdateFloatingDrawerGeometry();
  bool IsInDrawerOrRail(const QWidget *widget) const;

  NavigationRail *rail_;
  QWidget *rail_column_;
  QVBoxLayout *rail_buttons_layout_;
  QWidget *drawer_;
  QVBoxLayout *drawer_layout_;
  QHBoxLayout *header_layout_;
  QLabel *title_;
  QToolButton *button_hide_;
  QStackedWidget *stack_;
  QHBoxLayout *main_layout_;
  QPointer<QWidget> filtered_window_;
  bool drawer_visible_;
  bool drawer_floating_;
  int expanded_width_;

  QHash<QWidget*, FancyTabData*> tabs_;
  QHash<QWidget*, TabGroup> groups_;
  QHash<QWidget*, QWidget*> header_widgets_;
  QSet<QString> removed_tab_names_;
};

#endif  // SIDEBARWIDGET_H
