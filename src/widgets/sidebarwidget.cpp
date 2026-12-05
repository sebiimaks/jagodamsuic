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

#include "config.h"

#include <algorithm>
#include <utility>

#include <QApplication>
#include <QWidget>
#include <QList>
#include <QMultiMap>
#include <QString>
#include <QIcon>
#include <QFont>
#include <QSize>
#include <QVariant>
#include <QLabel>
#include <QTabBar>
#include <QToolButton>
#include <QStackedWidget>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLayoutItem>
#include <QPoint>
#include <QStyle>
#include <QEvent>
#include <QShowEvent>
#include <QResizeEvent>
#include <QSignalBlocker>

#include "core/settings.h"
#include "core/iconloader.h"
#include "fancytabdata.h"
#include "navigationrail.h"
#include "sidebarwidget.h"

using namespace Qt::Literals::StringLiterals;

const char *SidebarWidget::kCurrentTab = "current_tab";

namespace {
constexpr int kHeaderHeight = 44;
constexpr int kHeaderIconSize = 16;
constexpr int kRailButtonSize = 40;
constexpr int kDefaultDrawerWidth = 288;
constexpr int kMinimumFloatingDrawerWidth = 220;
// The part of the playlist a floating drawer leaves free, to click next to it.
constexpr int kFloatingDrawerPlaylistMargin = 96;
}  // namespace

SidebarWidget::SidebarWidget(QWidget *parent)
    : QWidget(parent),
      rail_(new NavigationRail(this)),
      rail_column_(new QWidget(this)),
      rail_buttons_layout_(new QVBoxLayout),
      drawer_(new QWidget(this)),
      drawer_layout_(new QVBoxLayout(drawer_)),
      header_layout_(nullptr),
      title_(new QLabel(this)),
      button_hide_(new QToolButton(this)),
      stack_(new QStackedWidget(this)),
      main_layout_(new QHBoxLayout(this)),
      drawer_visible_(true),
      drawer_floating_(false),
      expanded_width_(0) {

  // The rail, with the buttons at the bottom.
  rail_column_->setObjectName(u"sidebar_rail"_s);
  rail_column_->setFixedWidth(NavigationRail::kWidth);
  QVBoxLayout *rail_layout = new QVBoxLayout(rail_column_);
  rail_layout->setContentsMargins(0, 8, 0, 8);
  rail_layout->setSpacing(0);
  rail_layout->addWidget(rail_);
  rail_layout->addStretch();
  rail_buttons_layout_->setContentsMargins(0, 0, 0, 0);
  rail_buttons_layout_->setSpacing(2);
  rail_layout->addLayout(rail_buttons_layout_);

  // The drawer, with a header showing the name of the current tab and a button to hide the drawer.
  drawer_->setObjectName(u"sidebar_drawer"_s);
  drawer_->setAttribute(Qt::WA_StyledBackground, true);
  drawer_layout_->setContentsMargins(0, 0, 0, 0);
  drawer_layout_->setSpacing(0);

  QWidget *header = new QWidget(drawer_);
  header->setFixedHeight(kHeaderHeight);
  header_layout_ = new QHBoxLayout(header);
  header_layout_->setContentsMargins(8, 0, 8, 0);
  header_layout_->setSpacing(2);

  // The title is indented like the text of a header widget, which has room for its hover background.
  title_->setObjectName(u"sidebar_title"_s);
  QFont title_font = title_->font();
  title_font.setWeight(QFont::DemiBold);
  title_->setFont(title_font);
  title_->setContentsMargins(8, 0, 0, 0);
  header_layout_->addWidget(title_, 1);

  button_hide_->setObjectName(u"sidebar_hide_button"_s);
  button_hide_->setIcon(IconLoader::Load(u"symbolic-panel"_s));
  button_hide_->setIconSize(QSize(kHeaderIconSize, kHeaderIconSize));
  button_hide_->setAutoRaise(true);
  button_hide_->setToolTip(tr("Hide the panel"));
  button_hide_->setAccessibleName(tr("Hide the panel"));
  header_layout_->addWidget(button_hide_);

  drawer_layout_->addWidget(header);
  drawer_layout_->addWidget(stack_, 1);

  main_layout_->setContentsMargins(0, 0, 0, 0);
  main_layout_->setSpacing(0);
  main_layout_->addWidget(rail_column_);
  main_layout_->addWidget(drawer_, 1);

  QObject::connect(rail_, &QTabBar::currentChanged, this, &SidebarWidget::RailCurrentChanged);
  QObject::connect(rail_, &NavigationRail::TabActivated, this, &SidebarWidget::RailTabActivated);
  QObject::connect(button_hide_, &QToolButton::clicked, this, [this]() { Q_EMIT DrawerToggleRequested(false); });

}

SidebarWidget::~SidebarWidget() = default;

void SidebarWidget::AddTab(QWidget *widget_view, const QString &name, const QIcon &icon, const QString &label, const TabGroup group) {

  FancyTabData *tab = new FancyTabData(widget_view, name, icon, label, static_cast<int>(tabs_.count()), this);
  // The page is shown when the tab is enabled.
  tab->page()->hide();
  widget_view->show();
  tabs_.insert(widget_view, tab);
  groups_.insert(widget_view, group);
  removed_tab_names_.remove(name);

}

int SidebarWidget::InsertTab(const int preferred_index, FancyTabData *tab) {

  if (stack_->indexOf(tab->page()) < 0) {
    stack_->addWidget(tab->page());
    MovePageInFocusChain(tab->page());
  }

  // The label is the text of the tab for accessibility, the rail only paints the icon.
  const int index = rail_->insertTab(preferred_index, tab->icon(), tab->label());
  rail_->setTabData(index, QVariant::fromValue<FancyTabData*>(tab));
  rail_->setTabToolTip(index, tab->label());
  rail_->SetSecondGroup(tab, groups_.value(tab->widget_view(), TabGroup::Library) == TabGroup::Streaming);

  // The first tab becomes the current tab while it's inserted, before it has its data.
  if (index == rail_->currentIndex()) {
    RailCurrentChanged(index);
  }

  return index;

}

void SidebarWidget::MovePageInFocusChain(QWidget *page) {

  QList<QWidget*> page_widgets;
  for (QWidget *widget = button_hide_->nextInFocusChain(); widget && widget != button_hide_; widget = widget->nextInFocusChain()) {
    if (page->isAncestorOf(widget) && (widget->focusPolicy() & Qt::TabFocus)) {
      page_widgets << widget;
    }
  }

  QWidget *previous_widget = button_hide_;
  for (QWidget *widget : std::as_const(page_widgets)) {
    QWidget::setTabOrder(previous_widget, widget);
    previous_widget = widget;
  }

}

void SidebarWidget::SetHeaderWidget(QWidget *widget_view, QWidget *header_widget) {

  if (!widget_view || !header_widget || header_widgets_.value(widget_view, nullptr) == header_widget) return;

  if (QWidget *previous_header_widget = header_widgets_.value(widget_view, nullptr)) {
    header_layout_->removeWidget(previous_header_widget);
    previous_header_widget->hide();
  }

  header_widgets_.insert(widget_view, header_widget);
  header_layout_->insertWidget(header_layout_->indexOf(button_hide_), header_widget, 1, Qt::AlignLeft | Qt::AlignVCenter);

  // The keyboard focus goes from the rail to the header widget, then to the button hiding the drawer and to the page.
  // The widget is put after the widget taking the focus before the button, the widgets in between don't take the focus.
  QWidget *previous_widget = button_hide_->previousInFocusChain();
  while (previous_widget && previous_widget != button_hide_ && (previous_widget == header_widget || !(previous_widget->focusPolicy() & Qt::TabFocus))) {
    previous_widget = previous_widget->previousInFocusChain();
  }
  if (previous_widget && previous_widget != button_hide_ && (header_widget->focusPolicy() & Qt::TabFocus)) {
    QWidget::setTabOrder(previous_widget, header_widget);
  }

  FancyTabData *tab = rail_->tab_data(rail_->currentIndex());
  UpdateHeader(tab ? tab->widget_view() : nullptr);

}

void SidebarWidget::UpdateHeader(QWidget *widget_view) {

  QWidget *header_widget = header_widgets_.value(widget_view, nullptr);
  for (QWidget *widget : std::as_const(header_widgets_)) {
    if (widget != header_widget) widget->hide();
  }
  title_->setVisible(!header_widget);
  if (header_widget) header_widget->show();

}

bool SidebarWidget::EnableTab(QWidget *widget_view) {

  FancyTabData *tab = tabs_.value(widget_view, nullptr);
  if (!tab) return false;
  if (IndexOfTab(widget_view) >= 0) return true;

  (void)InsertTab(rail_->count(), tab);

  return true;

}

bool SidebarWidget::DisableTab(QWidget *widget_view) {

  FancyTabData *tab = tabs_.value(widget_view, nullptr);
  if (!tab) return false;

  const int index = IndexOfTab(widget_view);
  if (index < 0) return false;

  rail_->removeTab(index);
  stack_->removeWidget(tab->page());

  return true;

}

bool SidebarWidget::RemoveTab(QWidget *widget_view) {

  FancyTabData *tab = tabs_.value(widget_view, nullptr);
  if (!tab) return false;

  QWidget *header = header_widgets_.take(widget_view);
  QWidget *focus = QApplication::focusWidget();
  const bool removed_focus = focus && (focus == tab->page() || tab->page()->isAncestorOf(focus) ||
                                      (header && (focus == header || header->isAncestorOf(focus))));

  // Removing a tab may select another one. Synchronize the page and header only
  // after all the removed tab's widgets and bookkeeping are detached.
  {
    const QSignalBlocker blocker(rail_);
    rail_->RemoveTab(tab);
  }
  stack_->removeWidget(tab->page());
  if (header) {
    header_layout_->removeWidget(header);
    header->hide();
    header->setParent(widget_view);
  }
  widget_view->hide();
  widget_view->setParent(nullptr);
  tabs_.remove(widget_view);
  groups_.remove(widget_view);
  removed_tab_names_.insert(tab->name());
  delete tab->page();
  delete tab;

  // QTabBar can select a disabled/hidden neighbour on older Qt versions.
  // Reuse the same available-page fallback as saved selection restoration.
  setCurrentIndex(rail_->currentIndex());
  const int current = rail_->currentIndex();
  if (current < 0 || !rail_->isTabVisible(current) || !rail_->isTabEnabled(current)) {
    RailCurrentChanged(-1);
  }
  if (removed_focus) rail_->setFocus(Qt::OtherFocusReason);

  return true;

}

void SidebarWidget::SetTabVisible(QWidget *widget_view, const bool visible) {

  const int index = IndexOfTab(widget_view);
  if (index < 0 || rail_->isTabVisible(index) == visible) return;

  // A hidden tab is disabled too, since QTabBar before Qt 6.8 selects hidden tabs with the keys and the mouse wheel.
  if (visible) {
    rail_->setTabVisible(index, true);
    rail_->setTabEnabled(index, true);
  }
  else {
    rail_->setTabEnabled(index, false);
    rail_->setTabVisible(index, false);
  }
  rail_->updateGeometry();

}

int SidebarWidget::IndexOfTab(QWidget *widget_view) const {

  FancyTabData *tab = tabs_.value(widget_view, nullptr);
  if (!tab) return -1;

  for (int i = 0; i < rail_->count(); ++i) {
    if (rail_->tab_data(i) == tab) return i;
  }

  return -1;

}

int SidebarWidget::count() const {

  return rail_->count();

}

int SidebarWidget::currentIndex() const {

  return rail_->currentIndex();

}

void SidebarWidget::setCurrentIndex(int index) {

  // A saved tab, such as Devices, may be hidden now. QTabBar permits selecting
  // hidden or disabled tabs programmatically, so find an available page first.
  if (index < 0 || index >= rail_->count() || !rail_->isTabVisible(index) || !rail_->isTabEnabled(index)) {
    index = -1;
    for (int candidate = 0; candidate < rail_->count(); ++candidate) {
      if (rail_->isTabVisible(candidate) && rail_->isTabEnabled(candidate)) {
        index = candidate;
        break;
      }
    }
    if (index < 0) return;
  }

  const int previous_index = rail_->currentIndex();
  rail_->setCurrentIndex(index);
  if (previous_index == index) {
    RailCurrentChanged(index);
  }

}

void SidebarWidget::SetBadge(QWidget *widget_view, const int badge_count) {

  FancyTabData *tab = tabs_.value(widget_view, nullptr);
  if (tab) {
    rail_->SetBadge(tab, badge_count);
  }

}

QToolButton *SidebarWidget::AddRailButton(const QIcon &icon, const QString &text) {

  // The buttons come after the rail and the buttons before them in the focus chain, they're created after the drawer.
  QWidget *previous_widget = rail_;
  if (rail_buttons_layout_->count() > 0) {
    previous_widget = rail_buttons_layout_->itemAt(rail_buttons_layout_->count() - 1)->widget();
  }

  QToolButton *button = new QToolButton(rail_column_);
  button->setIcon(icon);
  button->setIconSize(QSize(NavigationRail::kIconSize, NavigationRail::kIconSize));
  button->setFixedSize(kRailButtonSize, kRailButtonSize);
  button->setAutoRaise(true);
  button->setToolTip(text);
  button->setAccessibleName(text);
  rail_buttons_layout_->addWidget(button, 0, Qt::AlignHCenter);
  QWidget::setTabOrder(previous_widget, button);

  return button;

}

void SidebarWidget::LoadSettings(const QString &settings_group) {

  Settings s;
  s.beginGroup(settings_group);
  QMultiMap<int, FancyTabData*> tabs_in_order;
  for (FancyTabData *tab : std::as_const(tabs_)) {
    int idx = s.value(u"tab_"_s + tab->name(), tab->index()).toInt();
    while (tabs_in_order.contains(idx)) { ++idx; }
    tabs_in_order.insert(idx, tab);
  }
  s.endGroup();

  for (QMultiMap<int, FancyTabData*>::iterator it = tabs_in_order.begin(); it != tabs_in_order.end(); ++it) {
    (void)InsertTab(it.key(), it.value());
  }

}

void SidebarWidget::SaveSettings(const QString &settings_group) {

  Settings s;
  s.beginGroup(settings_group);

  s.setValue(kCurrentTab, currentIndex());

  for (const QString &name : std::as_const(removed_tab_names_)) {
    s.remove(u"tab_"_s + name);
  }

  for (FancyTabData *tab : std::as_const(tabs_)) {
    const QString key = u"tab_"_s + tab->name();
    const int idx = IndexOfTab(tab->widget_view());
    if (idx < 0) {
      if (s.contains(key)) s.remove(key);
    }
    else {
      s.setValue(key, idx);
    }
  }

  s.endGroup();

}

void SidebarWidget::ReloadSettings() {

  rail_->update();
  update();

}

void SidebarWidget::SetDrawerVisible(const bool visible) {

  if (drawer_floating_) {
    drawer_visible_ = visible;
    if (visible) {
      UpdateFloatingDrawerGeometry();
      drawer_->raise();
      drawer_->show();
      // A click next to the drawer hides it.
      qApp->installEventFilter(this);
    }
    else {
      qApp->removeEventFilter(this);
      drawer_->hide();
    }
    return;
  }

  if (!visible && drawer_visible_ && drawer_->isVisible()) {
    expanded_width_ = width();
  }

  drawer_visible_ = visible;
  drawer_->setVisible(visible);

  // Without the drawer the sidebar is only as wide as the rail.
  setMaximumWidth(visible ? QWIDGETSIZE_MAX : NavigationRail::kWidth);

}

void SidebarWidget::showEvent(QShowEvent *e) {

  QWidget::showEvent(e);

  // The width of the window decides whether the drawer floats.
  QWidget *top_window = window();
  if (top_window != this && top_window != filtered_window_.data()) {
    if (filtered_window_) filtered_window_->removeEventFilter(this);
    filtered_window_ = top_window;
    filtered_window_->installEventFilter(this);
  }
  UpdateDrawerFloating();

}

void SidebarWidget::resizeEvent(QResizeEvent *e) {

  QWidget::resizeEvent(e);
  UpdateFloatingDrawerGeometry();

}

bool SidebarWidget::eventFilter(QObject *object, QEvent *event) {

  if (object == filtered_window_.data() && (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest)) {
    UpdateDrawerFloating();
    UpdateFloatingDrawerGeometry();
  }
  else if (drawer_floating_ && drawer_visible_ && event->type() == QEvent::MouseButtonPress) {
    // A click in the window next to the floating drawer hides it, clicks in the drawer, in the rail and in other windows, like menus, don't.
    const QWidget *widget = qobject_cast<QWidget*>(object);
    if (widget && widget->window() == filtered_window_.data() && !IsInDrawerOrRail(widget)) {
      Q_EMIT DrawerToggleRequested(false);
    }
  }

  return QWidget::eventFilter(object, event);

}

void SidebarWidget::UpdateDrawerFloating() {

  if (!filtered_window_ || !isVisible()) return;
  SetDrawerFloating(filtered_window_->width() < kFloatingDrawerWindowWidth);

}

void SidebarWidget::SetDrawerFloating(const bool floating) {

  if (floating == drawer_floating_) return;

  if (floating) {
    if (drawer_visible_ && drawer_->isVisible()) {
      expanded_width_ = width();
    }
    // The drawer is a child of the window now, so it can be over the playlist.
    main_layout_->removeWidget(drawer_);
    drawer_->setParent(filtered_window_.data());
  }
  else {
    qApp->removeEventFilter(this);
    drawer_->hide();
    drawer_->setParent(this);
    main_layout_->addWidget(drawer_, 1);
  }

  drawer_floating_ = floating;
  drawer_visible_ = false;
  drawer_->hide();
  setMaximumWidth(NavigationRail::kWidth);

  // The floating drawer has a line at its edge, it's over the playlist.
  drawer_->setProperty("floating", floating);
  drawer_->style()->unpolish(drawer_);
  drawer_->style()->polish(drawer_);

  Q_EMIT DrawerFloatingChanged(floating);

}

void SidebarWidget::UpdateFloatingDrawerGeometry() {

  if (!drawer_floating_ || !filtered_window_) return;

  // Next to the rail, as high as the sidebar, as wide as the drawer was next to the rail, while it leaves some of the playlist.
  const QPoint top_left = mapTo(filtered_window_.data(), QPoint(NavigationRail::kWidth, 0));
  const int preferred_width = expanded_width_ > NavigationRail::kWidth ? expanded_width_ - NavigationRail::kWidth : kDefaultDrawerWidth;
  const int available_width = filtered_window_->width() - top_left.x() - kFloatingDrawerPlaylistMargin;
  const int drawer_width = std::max(kMinimumFloatingDrawerWidth, std::min(preferred_width, available_width));
  drawer_->setGeometry(top_left.x(), top_left.y(), drawer_width, height());

}

bool SidebarWidget::IsInDrawerOrRail(const QWidget *widget) const {

  return widget == drawer_ || drawer_->isAncestorOf(widget) || widget == rail_column_ || rail_column_->isAncestorOf(widget);

}

void SidebarWidget::RailCurrentChanged(const int index) {

  FancyTabData *tab = rail_->tab_data(index);
  stack_->setVisible(tab != nullptr);
  if (tab) {
    stack_->setCurrentWidget(tab->page());
    title_->setText(tab->label());
    UpdateHeader(tab->widget_view());
  }
  else {
    title_->clear();
    UpdateHeader(nullptr);
  }

  Q_EMIT CurrentTabChanged(index);

}

void SidebarWidget::RailTabActivated(const int index) {

  if (index < 0) return;

  if (index == rail_->currentIndex()) {
    Q_EMIT DrawerToggleRequested(!drawer_visible_);
  }
  else if (!drawer_visible_) {
    Q_EMIT DrawerToggleRequested(true);
  }

}
