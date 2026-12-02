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

#include <QAction>
#include <QList>
#include <QMenu>
#include <QLabel>
#include <QFrame>
#include <QLayout>
#include <QString>
#include <QToolButton>

#include "core/settings.h"
#include "constants/playlistsettings.h"
#include "playlist/playlistcontainer.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The header of the playlist: the tabs, a slot for the summary, the filter field and the menu with the other playlist actions.
class PlaylistContainerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    SetClearButtonEnabled(true);
    container_ = std::make_unique<PlaylistContainer>();
    actions_.new_playlist = NewAction(u"New playlist"_s);
    actions_.load_playlist = NewAction(u"Load playlist"_s);
    actions_.save_playlist = NewAction(u"Save playlist"_s);
    actions_.clear_playlist = NewAction(u"Clear playlist"_s);
    actions_.next_playlist = NewAction(u"Next playlist"_s);
    actions_.previous_playlist = NewAction(u"Previous playlist"_s);
    actions_.last_playlist = NewAction(u"Last playlist"_s);
    actions_.active_playlist = NewAction(u"Active playlist"_s);
    actions_.close_playlist = NewAction(u"Close playlist"_s);
    actions_.save_all_playlists = NewAction(u"Save all playlists"_s);
    actions_.shuffle_playlist = NewAction(u"Shuffle playlist"_s);
    actions_.remove_duplicates = NewAction(u"Remove duplicates"_s);
    actions_.remove_unavailable = NewAction(u"Remove unavailable"_s);
    container_->SetActions(actions_);
  }

  void TearDown() override {
    container_.reset();
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.remove(QLatin1String(PlaylistSettings::kPlaylistClear));
    s.endGroup();
  }

  static void SetClearButtonEnabled(const bool enabled) {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kPlaylistClear, enabled);
    s.endGroup();
  }

  QAction *NewAction(const QString &text) {
    return new QAction(text, container_.get());
  }

  QMenu *Menu() const {
    QToolButton *menu_button = container_->findChild<QToolButton*>(u"menu_button"_s);
    return menu_button ? menu_button->menu() : nullptr;
  }

  // The actions of the menu as it is when it opens, without the separators.
  QList<QAction*> MenuActions() const {
    QMenu *menu = Menu();
    if (!menu) return QList<QAction*>();
    Q_EMIT menu->aboutToShow();
    QList<QAction*> actions;
    const QList<QAction*> menu_actions = menu->actions();
    for (QAction *action : menu_actions) {
      if (!action->isSeparator()) actions << action;
    }
    return actions;
  }

  int MenuSeparatorCount() const {
    int count = 0;
    const QList<QAction*> menu_actions = Menu()->actions();
    for (QAction *action : menu_actions) {
      if (action->isSeparator()) ++count;
    }
    return count;
  }

  std::unique_ptr<PlaylistContainer> container_;
  PlaylistContainer::Actions actions_;
};

}  // namespace

TEST_F(PlaylistContainerTest, MenuHasThePlaylistActions) {

  ASSERT_NE(nullptr, Menu());
  const QList<QAction*> expected = { actions_.new_playlist, actions_.load_playlist, actions_.save_playlist, actions_.save_all_playlists, actions_.shuffle_playlist, actions_.remove_duplicates, actions_.remove_unavailable, actions_.clear_playlist };
  EXPECT_EQ(expected, MenuActions());
  // The actions for the files of the playlists are apart from the ones changing the playlist.
  EXPECT_EQ(1, MenuSeparatorCount());

}

// Opening the menu again doesn't add the actions twice.
TEST_F(PlaylistContainerTest, MenuIsFilledOnce) {

  const qsizetype count = MenuActions().count();
  EXPECT_EQ(count, MenuActions().count());

}

// The setting for the clear button of the old toolbar decides whether clearing is in the menu.
TEST_F(PlaylistContainerTest, ClearFollowsTheClearButtonSetting) {

  SetClearButtonEnabled(false);
  container_->ReloadSettings();
  EXPECT_FALSE(MenuActions().contains(actions_.clear_playlist));

  SetClearButtonEnabled(true);
  container_->ReloadSettings();
  EXPECT_TRUE(MenuActions().contains(actions_.clear_playlist));

}

TEST_F(PlaylistContainerTest, HeaderWidgetIsBeforeTheFilterField) {

  QLabel *summary = new QLabel(u"30 tracks"_s);
  container_->AddHeaderWidget(summary);

  QWidget *header = summary->parentWidget();
  ASSERT_NE(nullptr, header);
  EXPECT_EQ(u"playlist_header"_s, header->objectName());

  QFrame *toolbar = container_->findChild<QFrame*>(u"toolbar"_s);
  ASSERT_NE(nullptr, toolbar);
  QLayout *layout = header->layout();
  ASSERT_NE(nullptr, layout);
  EXPECT_EQ(layout->indexOf(toolbar) - 1, layout->indexOf(summary));

}
