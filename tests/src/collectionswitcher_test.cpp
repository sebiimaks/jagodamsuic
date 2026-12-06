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

#include "gtest_include.h"

#include <QList>
#include <QString>
#include <QStringList>
#include <QMenu>
#include <QAction>
#include <QSignalSpy>
#include <QFont>
#include <QFontMetricsF>
#include <QPalette>
#include <QImage>
#include <QHBoxLayout>
#include <QFrame>
#include <cmath>

#include "core/settings.h"
#include "core/stylesheetloader.h"
#include "core/themetokens.h"
#include "constants/collectionsettings.h"
#include "collection/collectionlist.h"
#include "collection/collectionswitcher.h"
#include "widgets/headerdropdown.h"

using namespace Qt::Literals::StringLiterals;

namespace {

CollectionList::Item MakeItem(const int id, const QString &name, const QStringList &paths) {

  CollectionList::Item item;
  item.id = id;
  item.name = name;
  item.paths = paths;
  return item;

}

class CollectionSwitcherTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings().remove(QLatin1String(CollectionSettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings().remove(QLatin1String(CollectionSettings::kSettingsGroup));
  }

  // The texts of the menu, with - for a separator.
  static QStringList MenuTexts(const CollectionSwitcher &switcher) {
    QStringList texts;
    const QList<QAction*> actions = switcher.menu()->actions();
    for (const QAction *action : actions) {
      texts << (action->isSeparator() ? u"-"_s : action->text());
    }
    return texts;
  }

  static QAction *MenuAction(const CollectionSwitcher &switcher, const QString &text) {
    const QList<QAction*> actions = switcher.menu()->actions();
    for (QAction *action : actions) {
      if (action->text() == text) return action;
    }
    return nullptr;
  }
};

TEST_F(CollectionSwitcherTest, OneCollectionHasNoEntryForAllCollections) {

  CollectionList collection_list;
  CollectionSwitcher switcher;
  switcher.SetCollectionList(&collection_list);

  const QString name = CollectionList::DefaultCollectionName();
  EXPECT_EQ(QStringList() << name << u"-"_s << u"New collection..."_s << u"Manage collections..."_s, MenuTexts(switcher));
  EXPECT_EQ(name, switcher.text());
  ASSERT_NE(nullptr, MenuAction(switcher, name));
  EXPECT_TRUE(MenuAction(switcher, name)->isChecked());

}

TEST_F(CollectionSwitcherTest, ChoosingACollectionShowsIt) {

  CollectionList::Save(CollectionList::ItemList() << MakeItem(1, u"Music"_s, { u"/music"_s }) << MakeItem(2, u"Books & Talks"_s, { u"/books"_s }));
  CollectionList collection_list;
  CollectionSwitcher switcher;
  switcher.SetCollectionList(&collection_list);

  // An & in a name is shown, not made a shortcut.
  EXPECT_EQ(QStringList() << u"Music"_s << u"Books && Talks"_s << u"All collections"_s << u"-"_s << u"New collection..."_s << u"Manage collections..."_s, MenuTexts(switcher));

  QAction *action_books = MenuAction(switcher, u"Books && Talks"_s);
  ASSERT_NE(nullptr, action_books);
  action_books->trigger();
  EXPECT_EQ(2, collection_list.current_id());
  EXPECT_TRUE(action_books->isChecked());
  EXPECT_FALSE(MenuAction(switcher, u"Music"_s)->isChecked());
  EXPECT_EQ(u"Books && Talks"_s, switcher.text());
  EXPECT_EQ(u"Collection: Books & Talks"_s, switcher.accessibleName());

  MenuAction(switcher, u"All collections"_s)->trigger();
  EXPECT_EQ(CollectionList::kAllCollectionsId, collection_list.current_id());
  EXPECT_EQ(u"All collections"_s, switcher.text());

}

TEST_F(CollectionSwitcherTest, CommandsKeepTheShownCollection) {

  CollectionList::Save(CollectionList::ItemList() << MakeItem(1, u"Music"_s, {}) << MakeItem(2, u"Podcasts"_s, {}));
  CollectionList::SaveCurrentId(2);
  CollectionList collection_list;
  CollectionSwitcher switcher;
  switcher.SetCollectionList(&collection_list);

  QSignalSpy spy_new(&switcher, &CollectionSwitcher::NewCollectionRequested);
  QSignalSpy spy_manage(&switcher, &CollectionSwitcher::ManageCollectionsRequested);

  switcher.new_collection_action()->trigger();
  EXPECT_EQ(1, spy_new.count());
  switcher.manage_collections_action()->trigger();
  EXPECT_EQ(1, spy_manage.count());

  EXPECT_EQ(2, collection_list.current_id());
  EXPECT_TRUE(MenuAction(switcher, u"Podcasts"_s)->isChecked());

}

TEST_F(CollectionSwitcherTest, FollowsTheCollections) {

  CollectionList collection_list;
  CollectionSwitcher switcher;
  switcher.SetCollectionList(&collection_list);
  const int one_collection_width = switcher.sizeHint().width();

  CollectionList::Save(CollectionList::ItemList() << MakeItem(1, u"Music"_s, {}) << MakeItem(3, u"Podcasts and radio plays"_s, {}));
  collection_list.ReloadSettings();
  EXPECT_EQ(QStringList() << u"Music"_s << u"Podcasts and radio plays"_s << u"All collections"_s << u"-"_s << u"New collection..."_s << u"Manage collections..."_s, MenuTexts(switcher));

  collection_list.SetCurrent(3);
  EXPECT_EQ(u"Podcasts and radio plays"_s, switcher.text());
  EXPECT_TRUE(MenuAction(switcher, u"Podcasts and radio plays"_s)->isChecked());

  // The button fits the name, and can be narrower when the name is elided.
  EXPECT_GT(switcher.sizeHint().width(), one_collection_width);
  EXPECT_LT(switcher.minimumSizeHint().width(), switcher.sizeHint().width());

}


TEST_F(CollectionSwitcherTest, BoxIsHalfAgainAsWideAsItsName) {

  CollectionList::Save(CollectionList::ItemList() << MakeItem(1, u"FLAC (Classical music)"_s, {}));
  CollectionList collection_list;
  CollectionSwitcher switcher;
  switcher.SetCollectionList(&collection_list);

  // The padding, the name, the space and the chevron, half again as wide.
  QFont title_font = switcher.font();
  title_font.setWeight(QFont::DemiBold);
  const qreal content_width = 8 + std::ceil(QFontMetricsF(title_font).horizontalAdvance(u"FLAC (Classical music)"_s)) + 4 + 16 + 8;
  EXPECT_EQ(static_cast<int>(std::ceil(content_width * 1.5)), switcher.sizeHint().width());

}

TEST_F(CollectionSwitcherTest, SharedHeaderDropdownKeepsCollectionSizingAndLiteralText) {

  CollectionList::Save(CollectionList::ItemList() << MakeItem(1, u"Books & Talks"_s, {}));
  CollectionList collection_list;
  CollectionSwitcher collection;
  collection.SetCollectionList(&collection_list);
  HeaderDropdown header;
  header.SetLabel(u"Books & Talks"_s);
  EXPECT_EQ(collection.text(), header.text());
  EXPECT_EQ(collection.sizeHint(), header.sizeHint());
  EXPECT_EQ(collection.minimumSizeHint(), header.minimumSizeHint());
  header.SetWidthLabels({ u"Playlist Mode"_s, u"Album Mode"_s });
  header.SetLabel(u"Playlist Mode"_s);
  const QSize playlist_size = header.sizeHint();
  header.SetLabel(u"Album Mode"_s);
  EXPECT_EQ(playlist_size, header.sizeHint());

}

TEST_F(CollectionSwitcherTest, PlaylistHeaderDropdownUsesWindowTextWhenListsHaveTheOppositePalette) {

  // Apply the stylesheet to a host, as MainWindow does. Loading it directly on
  // the styled header makes its palette-change filter observe its own CSS polish.
  QWidget window;
  QPalette palette = window.palette();
  palette.setColor(QPalette::Window, Qt::white);
  palette.setColor(QPalette::WindowText, Qt::black);
  palette.setColor(QPalette::Base, Qt::black);
  palette.setColor(QPalette::Text, Qt::white);
  window.setPalette(palette);
  QFrame *header = new QFrame(&window);
  header->setObjectName(u"playlist_header"_s);
  QHBoxLayout *window_layout = new QHBoxLayout(&window);
  window_layout->setContentsMargins(0, 0, 0, 0);
  window_layout->addWidget(header);
  HeaderDropdown *dropdown = new HeaderDropdown(header);
  dropdown->SetLabel(u"Playlist Mode"_s);
  QHBoxLayout *layout = new QHBoxLayout(header);
  layout->setContentsMargins(8, 4, 8, 4);
  layout->addWidget(dropdown);
  StyleSheetLoader stylesheet;
  stylesheet.SetStyleSheet(&window, u":/style/strawberry.css"_s);
  window.resize(window.sizeHint());
  window.ensurePolished();
  window_layout->activate();
  layout->activate();
  QImage image(header->size(), QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::magenta);
  header->render(&image);
  // The actual header stylesheet uses Window, not the black list Base.
  const QColor background = image.pixelColor(1, 1);
  EXPECT_EQ(QColor(Qt::white), background);
  int readable_text_pixels = 0;
  const QRect text_area = dropdown->geometry().adjusted(8, 4, -28, -4);
  for (int y = text_area.top(); y <= text_area.bottom(); ++y) {
    for (int x = text_area.left(); x <= text_area.right(); ++x) {
      if (ThemeTokens::ContrastRatio(image.pixelColor(x, y), background) >= 4.5F) ++readable_text_pixels;
    }
  }
  EXPECT_GT(readable_text_pixels, 10);

}

}  // namespace
