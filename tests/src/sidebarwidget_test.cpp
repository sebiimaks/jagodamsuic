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

#include <memory>

#include "gtest_include.h"

#include <QWidget>
#include <QCoreApplication>
#include <QApplication>
#include <QLabel>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QToolButton>
#include <QList>
#include <QTest>
#include <QString>
#include <QIcon>
#include <QRect>
#include <QPoint>
#include <QStackedWidget>
#include <QSignalSpy>
#include <QKeyEvent>
#include <QPointer>

#include "core/settings.h"
#include "core/iconloader.h"
#include "widgets/fancytabdata.h"
#include "widgets/navigationrail.h"
#include "widgets/sidebarwidget.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kSettingsGroup[] = "SidebarWidgetTest";

// A sidebar like the one of the main window: three tabs of the collection and one of a streaming service.
class SidebarWidgetTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings().remove(QLatin1String(kSettingsGroup));
    sidebar_ = CreateSidebar(&views_);
  }

  void TearDown() override {
    sidebar_.reset();
    Settings().remove(QLatin1String(kSettingsGroup));
  }

  struct Views {
    QLabel *collection = nullptr;
    QLabel *queue = nullptr;
    QLabel *files = nullptr;
    QLabel *tidal = nullptr;
  };

  static std::unique_ptr<SidebarWidget> CreateSidebar(Views *views) {
    std::unique_ptr<SidebarWidget> sidebar = std::make_unique<SidebarWidget>();
    views->collection = new QLabel(u"Collection"_s);
    views->queue = new QLabel(u"Queue"_s);
    views->files = new QLabel(u"Files"_s);
    views->tidal = new QLabel(u"Tidal"_s);
    sidebar->AddTab(views->collection, u"collection"_s, IconLoader::Load(u"symbolic-collection"_s), u"Collection"_s);
    sidebar->AddTab(views->queue, u"queue"_s, IconLoader::Load(u"symbolic-queue"_s), u"Queue"_s);
    sidebar->AddTab(views->files, u"files"_s, IconLoader::Load(u"symbolic-files"_s), u"Files"_s);
    sidebar->AddTab(views->tidal, u"tidal"_s, QIcon(), u"Tidal"_s, SidebarWidget::TabGroup::Streaming);
    sidebar->LoadSettings(QLatin1String(kSettingsGroup));
    return sidebar;
  }

  QStackedWidget *Stack() const { return sidebar_->findChild<QStackedWidget*>(); }

  std::unique_ptr<SidebarWidget> sidebar_;
  Views views_;
};

}  // namespace

TEST_F(SidebarWidgetTest, TabsAreAddedInOrder) {

  ASSERT_EQ(4, sidebar_->count());
  EXPECT_EQ(0, sidebar_->IndexOfTab(views_.collection));
  EXPECT_EQ(1, sidebar_->IndexOfTab(views_.queue));
  EXPECT_EQ(2, sidebar_->IndexOfTab(views_.files));
  EXPECT_EQ(3, sidebar_->IndexOfTab(views_.tidal));
  EXPECT_EQ(-1, sidebar_->IndexOfTab(nullptr));

}

TEST_F(SidebarWidgetTest, CurrentTabShowsItsPage) {

  QSignalSpy spy(sidebar_.get(), &SidebarWidget::CurrentTabChanged);

  sidebar_->setCurrentIndex(2);
  EXPECT_EQ(2, sidebar_->currentIndex());
  ASSERT_NE(nullptr, Stack());
  EXPECT_EQ(views_.files->parentWidget(), Stack()->currentWidget());
  ASSERT_GE(spy.count(), 1);
  EXPECT_EQ(2, spy.last().at(0).toInt());

  // An index that's out of range selects the first tab.
  sidebar_->setCurrentIndex(42);
  EXPECT_EQ(0, sidebar_->currentIndex());
  EXPECT_EQ(views_.collection->parentWidget(), Stack()->currentWidget());

}

// The tabs of the streaming services are removed and added again when they're disabled and enabled in the settings.
TEST_F(SidebarWidgetTest, DisableAndEnableTab) {

  ASSERT_TRUE(sidebar_->DisableTab(views_.queue));
  EXPECT_EQ(3, sidebar_->count());
  EXPECT_EQ(-1, sidebar_->IndexOfTab(views_.queue));
  EXPECT_FALSE(sidebar_->DisableTab(views_.queue));

  ASSERT_TRUE(sidebar_->EnableTab(views_.queue));
  EXPECT_EQ(4, sidebar_->count());
  EXPECT_EQ(3, sidebar_->IndexOfTab(views_.queue));
  // Enabling a tab which is already there changes nothing.
  ASSERT_TRUE(sidebar_->EnableTab(views_.queue));
  EXPECT_EQ(4, sidebar_->count());

}

TEST_F(SidebarWidgetTest, RemoveTabDetachesTheViewAndItsHeader) {

  QWidget *view = views_.tidal;
  QPointer<QWidget> page = view->parentWidget();
  QPointer<FancyTabData> tab = sidebar_->rail()->tab_data(sidebar_->IndexOfTab(view));
  FancyTabData *removed_tab = tab.data();
  QPointer<QToolButton> header = new QToolButton;
  sidebar_->SetHeaderWidget(view, header);
  sidebar_->SetBadge(view, 7);

  ASSERT_TRUE(sidebar_->RemoveTab(view));
  std::unique_ptr<QWidget> detached_view(view);
  EXPECT_EQ(nullptr, view->parentWidget());
  EXPECT_TRUE(view->isHidden());
  EXPECT_TRUE(page.isNull());
  EXPECT_TRUE(tab.isNull());
  EXPECT_EQ(view, header->parentWidget());
  EXPECT_TRUE(header->isHidden());
  EXPECT_EQ(0, sidebar_->rail()->badge(removed_tab));
  EXPECT_EQ(3, sidebar_->count());
  EXPECT_EQ(3, Stack()->count());
  EXPECT_EQ(-1, sidebar_->IndexOfTab(view));
  EXPECT_FALSE(sidebar_->EnableTab(view));
  EXPECT_FALSE(sidebar_->RemoveTab(view));

  detached_view.reset();
  EXPECT_TRUE(header.isNull());

}

TEST_F(SidebarWidgetTest, RemovingCurrentTabSkipsUnavailablePages) {

  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.files));
  QToolButton *header = new QToolButton;
  sidebar_->SetHeaderWidget(views_.files, header);
  sidebar_->SetTabVisible(views_.queue, false);
  sidebar_->rail()->setTabEnabled(sidebar_->IndexOfTab(views_.tidal), false);
  sidebar_->SetDrawerVisible(false);
  QSignalSpy toggled(sidebar_.get(), &SidebarWidget::DrawerToggleRequested);

  ASSERT_TRUE(sidebar_->RemoveTab(views_.files));
  std::unique_ptr<QWidget> detached_view(views_.files);
  EXPECT_EQ(sidebar_->IndexOfTab(views_.collection), sidebar_->currentIndex());
  EXPECT_EQ(views_.collection->parentWidget(), Stack()->currentWidget());
  QLabel *title = sidebar_->findChild<QLabel*>(u"sidebar_title"_s);
  ASSERT_NE(nullptr, title);
  EXPECT_EQ(u"Collection"_s, title->text());
  EXPECT_FALSE(title->isHidden());
  EXPECT_TRUE(header->isHidden());
  EXPECT_FALSE(sidebar_->drawer_visible());
  EXPECT_TRUE(toggled.isEmpty());

}

TEST_F(SidebarWidgetTest, HiddenAndDisabledTabsCanBeRemoved) {

  sidebar_->SetTabVisible(views_.tidal, false);
  ASSERT_TRUE(sidebar_->RemoveTab(views_.tidal));
  std::unique_ptr<QWidget> detached_tidal(views_.tidal);
  ASSERT_TRUE(sidebar_->DisableTab(views_.files));
  ASSERT_TRUE(sidebar_->RemoveTab(views_.files));
  std::unique_ptr<QWidget> detached_files(views_.files);
  EXPECT_EQ(2, sidebar_->count());
  EXPECT_EQ(2, Stack()->count());
  EXPECT_EQ(views_.collection->parentWidget(), Stack()->currentWidget());

}

TEST_F(SidebarWidgetTest, RemovingTheLastTabAllowsAddingItAgain) {

  SidebarWidget sidebar;
  QWidget *view = new QLabel(u"Service"_s);
  sidebar.AddTab(view, u"service"_s, QIcon(), u"Service"_s, SidebarWidget::TabGroup::Streaming);
  ASSERT_TRUE(sidebar.EnableTab(view));
  ASSERT_TRUE(sidebar.RemoveTab(view));
  EXPECT_EQ(0, sidebar.count());
  EXPECT_EQ(-1, sidebar.currentIndex());
  QStackedWidget *stack = sidebar.findChild<QStackedWidget*>();
  ASSERT_NE(nullptr, stack);
  EXPECT_EQ(0, stack->count());
  EXPECT_TRUE(stack->isHidden());
  EXPECT_TRUE(sidebar.findChild<QLabel*>(u"sidebar_title"_s)->text().isEmpty());

  sidebar.AddTab(view, u"service"_s, QIcon(), u"Service"_s, SidebarWidget::TabGroup::Streaming);
  ASSERT_TRUE(sidebar.EnableTab(view));
  EXPECT_EQ(0, sidebar.currentIndex());
  EXPECT_EQ(view->parentWidget(), stack->currentWidget());
  EXPECT_FALSE(stack->isHidden());
  EXPECT_FALSE(view->isHidden());
  EXPECT_EQ(0, sidebar.rail()->badge(sidebar.rail()->tab_data(0)));

}

TEST_F(SidebarWidgetTest, RemovingTabsUpdatesTheStreamingDivider) {

  QWidget *qobuz = new QLabel(u"Qobuz"_s);
  sidebar_->AddTab(qobuz, u"qobuz"_s, QIcon(), u"Qobuz"_s, SidebarWidget::TabGroup::Streaming);
  ASSERT_TRUE(sidebar_->EnableTab(qobuz));
  NavigationRail *rail = sidebar_->rail();
  ASSERT_EQ(NavigationRail::kTabHeight, rail->tabRect(sidebar_->IndexOfTab(qobuz)).height());
  ASSERT_TRUE(sidebar_->RemoveTab(views_.tidal));
  EXPECT_EQ(NavigationRail::kTabHeight + NavigationRail::kDividerSpace, rail->tabRect(sidebar_->IndexOfTab(qobuz)).height());
  EXPECT_TRUE(rail->tabRect(sidebar_->IndexOfTab(qobuz)).contains(rail->ButtonRect(sidebar_->IndexOfTab(qobuz))));

  // Re-enabling a service appends it, with no stale badge or extra divider.
  sidebar_->AddTab(views_.tidal, u"tidal"_s, QIcon(), u"Tidal"_s, SidebarWidget::TabGroup::Streaming);
  ASSERT_TRUE(sidebar_->EnableTab(views_.tidal));
  EXPECT_EQ(4, sidebar_->IndexOfTab(views_.tidal));
  EXPECT_EQ(NavigationRail::kTabHeight, rail->tabRect(sidebar_->IndexOfTab(views_.tidal)).height());
  EXPECT_EQ(0, rail->badge(rail->tab_data(sidebar_->IndexOfTab(views_.tidal))));

}

TEST_F(SidebarWidgetTest, RemainingOrderAndSelectionAreSavedAfterRemoval) {

  sidebar_->rail()->moveTab(sidebar_->IndexOfTab(views_.files), 0);
  sidebar_->rail()->moveTab(sidebar_->IndexOfTab(views_.tidal), 1);
  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.queue));
  sidebar_->SaveSettings(QLatin1String(kSettingsGroup));
  ASSERT_TRUE(sidebar_->RemoveTab(views_.tidal));
  std::unique_ptr<QWidget> detached_view(views_.tidal);
  sidebar_->SaveSettings(QLatin1String(kSettingsGroup));

  Settings settings;
  settings.beginGroup(QLatin1String(kSettingsGroup));
  EXPECT_FALSE(settings.contains(u"tab_tidal"_s));
  const int selected_index = settings.value(SidebarWidget::kCurrentTab).toInt();
  settings.endGroup();
  Views restored_views;
  std::unique_ptr<SidebarWidget> restored = CreateSidebar(&restored_views);
  restored->setCurrentIndex(selected_index);
  EXPECT_EQ(0, restored->IndexOfTab(restored_views.files));
  EXPECT_EQ(1, restored->IndexOfTab(restored_views.collection));
  EXPECT_EQ(2, restored->IndexOfTab(restored_views.queue));
  EXPECT_EQ(restored->IndexOfTab(restored_views.queue), restored->currentIndex());
  EXPECT_EQ(3, restored->IndexOfTab(restored_views.tidal));

}

TEST_F(SidebarWidgetTest, RemovingTheFocusedPageReturnsFocusToTheRail) {

  QWidget window;
  window.resize(1100, 600);
  auto *layout = new QHBoxLayout(&window);
  auto *sidebar = new SidebarWidget(&window);
  layout->addWidget(sidebar);
  auto *first = new QLineEdit;
  auto *second = new QLineEdit;
  sidebar->AddTab(first, u"first"_s, QIcon(), u"First"_s);
  sidebar->AddTab(second, u"second"_s, QIcon(), u"Second"_s, SidebarWidget::TabGroup::Streaming);
  sidebar->LoadSettings(QLatin1String(kSettingsGroup));
  sidebar->setCurrentIndex(sidebar->IndexOfTab(second));
  window.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&window));
  window.activateWindow();
  second->setFocus();
  ASSERT_TRUE(QTest::qWaitFor([second]() { return second->hasFocus(); }));

  ASSERT_TRUE(sidebar->RemoveTab(second));
  std::unique_ptr<QWidget> detached_view(second);
  EXPECT_TRUE(sidebar->rail()->hasFocus());
  EXPECT_EQ(sidebar->IndexOfTab(first), sidebar->currentIndex());

}

// The order of the tabs is kept when the user moves them, with the same settings as the old sidebar.
TEST_F(SidebarWidgetTest, OrderIsSaved) {

  sidebar_->rail()->moveTab(2, 0);
  ASSERT_EQ(0, sidebar_->IndexOfTab(views_.files));
  sidebar_->setCurrentIndex(1);
  sidebar_->SaveSettings(QLatin1String(kSettingsGroup));

  Views views;
  std::unique_ptr<SidebarWidget> sidebar = CreateSidebar(&views);
  EXPECT_EQ(0, sidebar->IndexOfTab(views.files));
  EXPECT_EQ(1, sidebar->IndexOfTab(views.collection));
  EXPECT_EQ(2, sidebar->IndexOfTab(views.queue));
  EXPECT_EQ(3, sidebar->IndexOfTab(views.tidal));

  Settings s;
  s.beginGroup(QLatin1String(kSettingsGroup));
  EXPECT_EQ(1, s.value(SidebarWidget::kCurrentTab).toInt());
  s.endGroup();

}

// Clicking the current tab asks to hide the drawer, and clicking another tab asks to show it again.
TEST_F(SidebarWidgetTest, ClickingTabsTogglesTheDrawer) {

  QSignalSpy spy(sidebar_.get(), &SidebarWidget::DrawerToggleRequested);

  Q_EMIT sidebar_->rail()->tabBarClicked(sidebar_->currentIndex());
  ASSERT_EQ(1, spy.count());
  EXPECT_FALSE(spy.last().at(0).toBool());

  sidebar_->SetDrawerVisible(false);
  Q_EMIT sidebar_->rail()->tabBarClicked(1);
  ASSERT_EQ(2, spy.count());
  EXPECT_TRUE(spy.last().at(0).toBool());

  // Another tab while the drawer is shown only switches the page.
  sidebar_->SetDrawerVisible(true);
  Q_EMIT sidebar_->rail()->tabBarClicked(2);
  EXPECT_EQ(2, spy.count());

}

TEST_F(SidebarWidgetTest, KeyboardActivationTogglesTheDrawer) {

  QObject::connect(sidebar_.get(), &SidebarWidget::DrawerToggleRequested, sidebar_.get(), &SidebarWidget::SetDrawerVisible);
  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.files));
  NavigationRail *rail = sidebar_->rail();

  for (const Qt::Key key : { Qt::Key_Return, Qt::Key_Enter, Qt::Key_Space }) {
    sidebar_->SetDrawerVisible(false);
    QTest::keyClick(rail, key);
    EXPECT_TRUE(sidebar_->drawer_visible());
    EXPECT_EQ(views_.files->parentWidget(), Stack()->currentWidget());

    // Holding the key must not repeatedly open and close the drawer.
    QKeyEvent repeat(QEvent::KeyPress, key, Qt::NoModifier, QString(), true);
    QCoreApplication::sendEvent(rail, &repeat);
    EXPECT_TRUE(sidebar_->drawer_visible());

    QTest::keyClick(rail, key);
    EXPECT_FALSE(sidebar_->drawer_visible());
  }

}

TEST_F(SidebarWidgetTest, VerticalKeysSkipUnavailableTabs) {

  NavigationRail *rail = sidebar_->rail();
  sidebar_->SetTabVisible(views_.queue, false);
  rail->setTabEnabled(sidebar_->IndexOfTab(views_.files), false);
  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.collection));

  QTest::keyClick(rail, Qt::Key_Down);
  EXPECT_EQ(sidebar_->IndexOfTab(views_.tidal), sidebar_->currentIndex());
  EXPECT_EQ(views_.tidal->parentWidget(), Stack()->currentWidget());
  QTest::keyClick(rail, Qt::Key_Down);
  EXPECT_EQ(sidebar_->IndexOfTab(views_.tidal), sidebar_->currentIndex());

  QTest::keyClick(rail, Qt::Key_Up);
  EXPECT_EQ(sidebar_->IndexOfTab(views_.collection), sidebar_->currentIndex());
  QTest::keyClick(rail, Qt::Key_Up);
  EXPECT_EQ(sidebar_->IndexOfTab(views_.collection), sidebar_->currentIndex());

  // The horizontal arrow keys keep QTabBar's existing behavior.
  QTest::keyClick(rail, Qt::Key_Right);
  EXPECT_EQ(sidebar_->IndexOfTab(views_.tidal), sidebar_->currentIndex());
  QTest::keyClick(rail, Qt::Key_Left);
  EXPECT_EQ(sidebar_->IndexOfTab(views_.collection), sidebar_->currentIndex());

}

// Without the drawer, the sidebar is as narrow as the rail, so the playlist gets the room.
TEST_F(SidebarWidgetTest, HiddenDrawerLeavesTheRail) {

  sidebar_->SetDrawerVisible(false);
  EXPECT_FALSE(sidebar_->drawer_visible());
  EXPECT_EQ(NavigationRail::kWidth, sidebar_->maximumWidth());

  sidebar_->SetDrawerVisible(true);
  EXPECT_TRUE(sidebar_->drawer_visible());
  EXPECT_EQ(QWIDGETSIZE_MAX, sidebar_->maximumWidth());

}

TEST_F(SidebarWidgetTest, BadgeOnTab) {

  sidebar_->SetBadge(views_.queue, 3);
  NavigationRail *rail = sidebar_->rail();
  EXPECT_EQ(3, rail->badge(rail->tab_data(sidebar_->IndexOfTab(views_.queue))));
  EXPECT_EQ(0, rail->badge(rail->tab_data(sidebar_->IndexOfTab(views_.files))));

  sidebar_->SetBadge(views_.queue, 0);
  EXPECT_EQ(0, rail->badge(rail->tab_data(sidebar_->IndexOfTab(views_.queue))));

}

// Regression test: after a tab was moved, the tab starting the second group was painted lower, with the room for the line above it, while QTabBar kept its old size, so a click on the lower part of its button selected the tab below.
TEST_F(SidebarWidgetTest, MovedTabsKeepTheirButtonsInside) {

  SidebarWidget sidebar;
  QLabel *collection = new QLabel(u"Collection"_s);
  QLabel *tidal = new QLabel(u"Tidal"_s);
  QLabel *qobuz = new QLabel(u"Qobuz"_s);
  sidebar.AddTab(collection, u"collection"_s, IconLoader::Load(u"symbolic-collection"_s), u"Collection"_s);
  sidebar.AddTab(tidal, u"tidal"_s, QIcon(), u"Tidal"_s, SidebarWidget::TabGroup::Streaming);
  sidebar.AddTab(qobuz, u"qobuz"_s, QIcon(), u"Qobuz"_s, SidebarWidget::TabGroup::Streaming);
  sidebar.LoadSettings(QLatin1String(kSettingsGroup));

  NavigationRail *rail = sidebar.rail();
  ASSERT_EQ(1, sidebar.IndexOfTab(tidal));
  // The tabs are laid out before they're moved, like in the window.
  ASSERT_EQ(NavigationRail::kTabHeight + NavigationRail::kDividerSpace, rail->tabRect(1).height());

  // Qobuz is moved before Tidal, so it starts the group now.
  rail->moveTab(sidebar.IndexOfTab(qobuz), 1);
  ASSERT_EQ(1, sidebar.IndexOfTab(qobuz));

  for (int index = 0; index < rail->count(); ++index) {
    const QRect button_rect = rail->ButtonRect(index);
    EXPECT_TRUE(rail->tabRect(index).contains(button_rect)) << index;
    EXPECT_EQ(index, rail->tabAt(QPoint(button_rect.center().x(), button_rect.bottom()))) << index;
  }

}

// A hidden tab keeps its place, so the saved order of the tabs stays the same, and it comes back where it was.
TEST_F(SidebarWidgetTest, HiddenTabKeepsItsPlace) {

  NavigationRail *rail = sidebar_->rail();
  const int files_index = sidebar_->IndexOfTab(views_.files);
  const QPoint files_position = rail->tabRect(files_index).center();

  sidebar_->SetTabVisible(views_.files, false);
  EXPECT_EQ(files_index, sidebar_->IndexOfTab(views_.files));
  EXPECT_FALSE(rail->isTabVisible(files_index));
  // It's disabled too, so the keys and the mouse wheel don't select it.
  EXPECT_FALSE(rail->isTabEnabled(files_index));
  EXPECT_TRUE(rail->tabRect(files_index).isEmpty());
  // It can't be clicked where it was, the tab after it moved up.
  EXPECT_NE(files_index, rail->tabAt(files_position));

  sidebar_->SetTabVisible(views_.files, true);
  EXPECT_EQ(files_index, sidebar_->IndexOfTab(views_.files));
  EXPECT_TRUE(rail->isTabVisible(files_index));
  EXPECT_TRUE(rail->isTabEnabled(files_index));

}

TEST_F(SidebarWidgetTest, HidingTheCurrentTabShowsAnother) {

  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.files));
  sidebar_->SetTabVisible(views_.files, false);

  EXPECT_NE(sidebar_->IndexOfTab(views_.files), sidebar_->currentIndex());
  EXPECT_FALSE(views_.files->isVisibleTo(Stack()));

}

// Like restoring Devices after the device has been unplugged between sessions.
TEST_F(SidebarWidgetTest, RestoringAnUnavailableTabSelectsAnAvailablePage) {

  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.files));
  sidebar_->SaveSettings(QLatin1String(kSettingsGroup));
  sidebar_->SetTabVisible(views_.files, false);

  // The fallback must also skip unavailable tabs at the beginning of the rail.
  sidebar_->SetTabVisible(views_.collection, false);
  sidebar_->rail()->setTabEnabled(sidebar_->IndexOfTab(views_.queue), false);
  Settings settings;
  settings.beginGroup(QLatin1String(kSettingsGroup));
  sidebar_->setCurrentIndex(settings.value(SidebarWidget::kCurrentTab).toInt());
  EXPECT_EQ(sidebar_->IndexOfTab(views_.tidal), sidebar_->currentIndex());
  EXPECT_EQ(views_.tidal->parentWidget(), Stack()->currentWidget());

  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.queue));
  EXPECT_EQ(sidebar_->IndexOfTab(views_.tidal), sidebar_->currentIndex());
  sidebar_->setCurrentIndex(42);
  EXPECT_EQ(sidebar_->IndexOfTab(views_.tidal), sidebar_->currentIndex());

}

TEST_F(SidebarWidgetTest, RestoringATabWithNoneAvailableDoesNothing) {

  for (QWidget *view : { views_.collection, views_.queue, views_.files, views_.tidal }) {
    sidebar_->SetTabVisible(view, false);
  }
  const int previous_index = sidebar_->currentIndex();
  QSignalSpy changed_spy(sidebar_.get(), &SidebarWidget::CurrentTabChanged);
  QSignalSpy toggle_spy(sidebar_.get(), &SidebarWidget::DrawerToggleRequested);
  sidebar_->setCurrentIndex(2);
  sidebar_->setCurrentIndex(42);
  QTest::keyClick(sidebar_->rail(), Qt::Key_Up);
  QTest::keyClick(sidebar_->rail(), Qt::Key_Down);
  QTest::keyClick(sidebar_->rail(), Qt::Key_Return);
  EXPECT_EQ(previous_index, sidebar_->currentIndex());
  EXPECT_TRUE(changed_spy.isEmpty());
  EXPECT_TRUE(toggle_spy.isEmpty());

  SidebarWidget empty_sidebar;
  empty_sidebar.setCurrentIndex(0);
  EXPECT_EQ(-1, empty_sidebar.currentIndex());

}

// A hidden tab doesn't count for the groups: when the first streaming service is hidden, the next one has the line above it.
TEST_F(SidebarWidgetTest, HiddenTabsDontCountForTheGroups) {

  SidebarWidget sidebar;
  QLabel *collection = new QLabel(u"Collection"_s);
  QLabel *tidal = new QLabel(u"Tidal"_s);
  QLabel *qobuz = new QLabel(u"Qobuz"_s);
  sidebar.AddTab(collection, u"collection"_s, IconLoader::Load(u"symbolic-collection"_s), u"Collection"_s);
  sidebar.AddTab(tidal, u"tidal"_s, QIcon(), u"Tidal"_s, SidebarWidget::TabGroup::Streaming);
  sidebar.AddTab(qobuz, u"qobuz"_s, QIcon(), u"Qobuz"_s, SidebarWidget::TabGroup::Streaming);
  sidebar.LoadSettings(QLatin1String(kSettingsGroup));

  NavigationRail *rail = sidebar.rail();
  ASSERT_EQ(NavigationRail::kTabHeight, rail->tabRect(sidebar.IndexOfTab(qobuz)).height());

  sidebar.SetTabVisible(tidal, false);
  EXPECT_EQ(NavigationRail::kTabHeight + NavigationRail::kDividerSpace, rail->tabRect(sidebar.IndexOfTab(qobuz)).height());
  EXPECT_EQ(2 * NavigationRail::kTabHeight + NavigationRail::kDividerSpace, rail->sizeHint().height());

}

// In a narrow window the drawer floats over the playlist next to the rail, so the playlist keeps its width, a click next to it asks to hide it, and in a wide window it's next to the rail again.
TEST_F(SidebarWidgetTest, DrawerFloatsInNarrowWindows) {

  QWidget window;
  QHBoxLayout *layout = new QHBoxLayout(&window);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  SidebarWidget *sidebar = new SidebarWidget(&window);
  sidebar->AddTab(new QLabel(u"Collection"_s), u"collection"_s, IconLoader::Load(u"symbolic-collection"_s), u"Collection"_s);
  sidebar->LoadSettings(QLatin1String(kSettingsGroup));
  QWidget *playlist = new QWidget(&window);
  layout->addWidget(sidebar);
  layout->addWidget(playlist, 1);
  // Like the main window, which hides and shows the drawer when it's asked.
  QObject::connect(sidebar, &SidebarWidget::DrawerToggleRequested, sidebar, &SidebarWidget::SetDrawerVisible);
  QSignalSpy floating_spy(sidebar, &SidebarWidget::DrawerFloatingChanged);

  window.resize(SidebarWidget::kFloatingDrawerWindowWidth - 200, 600);
  window.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&window));

  ASSERT_TRUE(sidebar->drawer_floating());
  EXPECT_EQ(1, floating_spy.count());
  QWidget *drawer = window.findChild<QWidget*>(u"sidebar_drawer"_s);
  ASSERT_NE(nullptr, drawer);
  EXPECT_EQ(&window, drawer->parentWidget());
  EXPECT_FALSE(drawer->isVisible());
  // The layout gives the playlist the room of the drawer.
  ASSERT_TRUE(QTest::qWaitFor([sidebar]() { return sidebar->width() == NavigationRail::kWidth; }, 5000)) << sidebar->width();

  // A keyboard user can open the drawer even though narrow windows start with it closed.
  QTest::keyClick(sidebar->rail(), Qt::Key_Return);
  EXPECT_TRUE(drawer->isVisible());
  EXPECT_EQ(sidebar->mapTo(&window, QPoint(NavigationRail::kWidth, 0)), drawer->geometry().topLeft());
  EXPECT_EQ(sidebar->height(), drawer->height());
  EXPECT_LT(drawer->geometry().right(), window.width() - 1);

  QSignalSpy toggle_spy(sidebar, &SidebarWidget::DrawerToggleRequested);
  QTest::mouseClick(playlist, Qt::LeftButton, Qt::NoModifier, QPoint(playlist->width() - 10, playlist->height() / 2));
  EXPECT_EQ(1, toggle_spy.count());
  EXPECT_FALSE(drawer->isVisible());

  window.resize(SidebarWidget::kFloatingDrawerWindowWidth + 200, 600);
  ASSERT_TRUE(QTest::qWaitFor([sidebar]() { return !sidebar->drawer_floating(); }, 5000));
  EXPECT_EQ(2, floating_spy.count());
  EXPECT_EQ(sidebar, drawer->parentWidget());

}

// Like in the main window, the view of the page is created before the sidebar, and the buttons of the rail after the drawer.
// The keyboard focus goes from the rail and its buttons to the drawer, then to the rest of the window.
TEST_F(SidebarWidgetTest, FocusGoesFromTheRailToTheDrawer) {

  QWidget window;
  QLineEdit *view = new QLineEdit(&window);
  QHBoxLayout *layout = new QHBoxLayout(&window);
  SidebarWidget *sidebar = new SidebarWidget(&window);
  QLineEdit *playlist = new QLineEdit(&window);
  layout->addWidget(sidebar);
  layout->addWidget(playlist, 1);
  sidebar->AddTab(view, u"collection"_s, IconLoader::Load(u"symbolic-collection"_s), u"Collection"_s);
  sidebar->LoadSettings(QLatin1String(kSettingsGroup));
  QToolButton *settings_button = sidebar->AddRailButton(QIcon(), u"Settings"_s);
  QToolButton *menu_button = sidebar->AddRailButton(QIcon(), u"Menu"_s);
  QToolButton *hide_button = window.findChild<QToolButton*>(u"sidebar_hide_button"_s);
  ASSERT_NE(nullptr, hide_button);

  // The scroll buttons of the rail, shown when its tabs don't fit, don't take the focus, the keys scroll to the tabs.
  const QList<QToolButton*> scroll_buttons = sidebar->rail()->findChildren<QToolButton*>();
  for (const QToolButton *scroll_button : scroll_buttons) {
    EXPECT_EQ(Qt::NoFocus, scroll_button->focusPolicy());
  }

  // The widgets taking the focus with the tab key, in the order of the focus chain, starting at the rail.
  QList<QWidget*> focus_order;
  QWidget *widget = sidebar->rail();
  do {
    if ((widget->focusPolicy() & Qt::TabFocus) && !widget->isHidden()) {
      focus_order << widget;
    }
    widget = widget->nextInFocusChain();
  } while (widget != sidebar->rail());

  EXPECT_EQ(QList<QWidget*>() << sidebar->rail() << settings_button << menu_button << hide_button << view << playlist, focus_order);

}

// A tab can show a widget in the header of the drawer instead of its title, like the collection to show for the collection view.
TEST_F(SidebarWidgetTest, HeaderWidgetReplacesTheTitleOfItsTab) {

  QLabel *title = sidebar_->findChild<QLabel*>(u"sidebar_title"_s);
  QToolButton *hide_button = sidebar_->findChild<QToolButton*>(u"sidebar_hide_button"_s);
  ASSERT_NE(nullptr, title);
  ASSERT_NE(nullptr, hide_button);

  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.queue));
  QToolButton *header_widget = new QToolButton;
  header_widget->setText(u"Music"_s);
  sidebar_->SetHeaderWidget(views_.collection, header_widget);
  EXPECT_EQ(hide_button->parentWidget(), header_widget->parentWidget());
  EXPECT_TRUE(header_widget->isHidden());
  EXPECT_FALSE(title->isHidden());

  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.collection));
  EXPECT_FALSE(header_widget->isHidden());
  EXPECT_TRUE(title->isHidden());

  sidebar_->setCurrentIndex(sidebar_->IndexOfTab(views_.files));
  EXPECT_TRUE(header_widget->isHidden());
  EXPECT_FALSE(title->isHidden());
  EXPECT_EQ(u"Files"_s, title->text());

}

// The header widget comes after the rail and before the button hiding the drawer.
TEST_F(SidebarWidgetTest, FocusGoesFromTheRailToTheHeaderWidget) {

  QWidget window;
  QLineEdit *view = new QLineEdit(&window);
  // Like the collection switcher, made by the view before it's put in the header.
  QToolButton *header_widget = new QToolButton(&window);
  QHBoxLayout *layout = new QHBoxLayout(&window);
  SidebarWidget *sidebar = new SidebarWidget(&window);
  QLineEdit *playlist = new QLineEdit(&window);
  layout->addWidget(sidebar);
  layout->addWidget(playlist, 1);
  sidebar->AddTab(view, u"collection"_s, IconLoader::Load(u"symbolic-collection"_s), u"Collection"_s);
  sidebar->LoadSettings(QLatin1String(kSettingsGroup));
  // Like the main window, which adds the menu button after the header widget.
  QToolButton *settings_button = sidebar->AddRailButton(QIcon(), u"Settings"_s);
  sidebar->SetHeaderWidget(view, header_widget);
  QToolButton *menu_button = sidebar->AddRailButton(QIcon(), u"Menu"_s);
  QToolButton *hide_button = window.findChild<QToolButton*>(u"sidebar_hide_button"_s);
  ASSERT_NE(nullptr, hide_button);

  QList<QWidget*> focus_order;
  QWidget *widget = sidebar->rail();
  do {
    if ((widget->focusPolicy() & Qt::TabFocus) && !widget->isHidden()) {
      focus_order << widget;
    }
    widget = widget->nextInFocusChain();
  } while (widget != sidebar->rail());

  EXPECT_EQ(QList<QWidget*>() << sidebar->rail() << settings_button << menu_button << header_widget << hide_button << view << playlist, focus_order);

}

// The first tab of the streaming services has room for the line separating them from the collection.
TEST_F(SidebarWidgetTest, StreamingTabsStartASecondGroup) {

  NavigationRail *rail = sidebar_->rail();
  EXPECT_EQ(NavigationRail::kTabHeight, rail->tabRect(sidebar_->IndexOfTab(views_.files)).height());
  EXPECT_EQ(NavigationRail::kTabHeight + NavigationRail::kDividerSpace, rail->tabRect(sidebar_->IndexOfTab(views_.tidal)).height());
  EXPECT_EQ(NavigationRail::kWidth, rail->sizeHint().width());

}
