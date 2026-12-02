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

#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QSignalSpy>

#include "core/settings.h"
#include "constants/collectionsettings.h"
#include "collection/collectiondirectory.h"
#include "collection/collectionlist.h"

using namespace Qt::Literals::StringLiterals;

namespace {

CollectionList::Item MakeItem(const int id, const QString &name, const QStringList &paths) {

  CollectionList::Item item;
  item.id = id;
  item.name = name;
  item.paths = paths;
  return item;

}

CollectionDirectory MakeDirectory(const int id, const QString &path) {

  CollectionDirectory directory;
  directory.id = id;
  directory.path = path;
  return directory;

}

class CollectionListTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings().remove(QLatin1String(CollectionSettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings().remove(QLatin1String(CollectionSettings::kSettingsGroup));
  }

  const CollectionList::ItemList music_and_audiobooks_ = {
    MakeItem(1, u"Music"_s, { u"/home/user/Music"_s }),
    MakeItem(2, u"Audiobooks"_s, { u"/home/user/Audiobooks"_s, u"/media/books"_s }),
  };
};

TEST_F(CollectionListTest, WithoutSavedCollectionsThereIsOneForAllFolders) {

  const CollectionList::ItemList items = CollectionList::Load();
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(CollectionList::kDefaultCollectionId, items[0].id);
  EXPECT_EQ(CollectionList::DefaultCollectionName(), items[0].name);
  EXPECT_TRUE(items[0].paths.isEmpty());

  // Every folder belongs to it.
  EXPECT_EQ(CollectionList::kDefaultCollectionId, CollectionList::IdForPath(items, u"/home/user/Music"_s));

}

TEST_F(CollectionListTest, SavedCollectionsAreLoadedAgain) {

  const CollectionList::ItemList items = {
    MakeItem(1, u"Music"_s, { u"/home/user/Music"_s }),
    MakeItem(3, u"Audiobooks"_s, { u"/home/user/Audio, books"_s, u"/media/books"_s }),
    MakeItem(4, u"Empty"_s, {}),
  };
  CollectionList::Save(items);
  EXPECT_EQ(items, CollectionList::Load());

  // Saving fewer collections doesn't keep the ones from before.
  CollectionList::Save({ items[1] });
  EXPECT_EQ(CollectionList::ItemList({ items[1] }), CollectionList::Load());

}

TEST_F(CollectionListTest, InvalidSavedCollectionsAreSkipped) {

  CollectionList::Save({
    MakeItem(0, u"All"_s, { u"/a"_s }),
    MakeItem(2, u"Music"_s, { u"/music"_s, u""_s }),
    MakeItem(2, u"Same id"_s, { u"/b"_s }),
    MakeItem(5, u"  "_s, { u"/music"_s, u"/c"_s }),
  });

  const CollectionList::ItemList items = CollectionList::Load();
  ASSERT_EQ(2, items.count());
  EXPECT_EQ(MakeItem(2, u"Music"_s, { u"/music"_s }), items[0]);
  // A folder belongs to one collection, and a collection always has a name.
  EXPECT_EQ(5, items[1].id);
  EXPECT_FALSE(items[1].name.isEmpty());
  EXPECT_EQ(QStringList({ u"/c"_s }), items[1].paths);

}

TEST_F(CollectionListTest, FoldersNoCollectionHasBelongToTheFirst) {

  EXPECT_EQ(1, CollectionList::IdForPath(music_and_audiobooks_, u"/home/user/Music"_s));
  EXPECT_EQ(2, CollectionList::IdForPath(music_and_audiobooks_, u"/media/books"_s));
  EXPECT_EQ(1, CollectionList::IdForPath(music_and_audiobooks_, u"/somewhere/else"_s));
  EXPECT_EQ(-1, CollectionList::IdForPath(CollectionList::ItemList(), u"/somewhere/else"_s));

}

TEST_F(CollectionListTest, OverlappingFoldersAreFound) {

  int collection_id = 0;
  EXPECT_EQ(u"/media/books"_s, CollectionList::OverlappingPath(music_and_audiobooks_, u"/media/books"_s, &collection_id));
  EXPECT_EQ(2, collection_id);
  EXPECT_EQ(u"/home/user/Music"_s, CollectionList::OverlappingPath(music_and_audiobooks_, u"/home/user/Music/Jazz"_s, &collection_id));
  EXPECT_EQ(1, collection_id);
  EXPECT_EQ(u"/home/user/Music"_s, CollectionList::OverlappingPath(music_and_audiobooks_, u"/home/user"_s));

  // A folder with a name starting like another folder is not in it.
  EXPECT_EQ(QString(), CollectionList::OverlappingPath(music_and_audiobooks_, u"/home/user/Music2"_s, &collection_id));
  EXPECT_EQ(-1, collection_id);
  EXPECT_EQ(QString(), CollectionList::OverlappingPath(music_and_audiobooks_, u"/home/user/Mus"_s));

  // The root folder contains every folder.
  EXPECT_FALSE(CollectionList::OverlappingPath(music_and_audiobooks_, u"/"_s).isEmpty());
  EXPECT_EQ(u"/"_s, CollectionList::OverlappingPath({ MakeItem(1, u"Root"_s, { u"/"_s }) }, u"/media"_s));

}

TEST_F(CollectionListTest, DirectoryIdsOfACollection) {

  QMap<int, CollectionDirectory> directories;
  directories.insert(10, MakeDirectory(10, u"/home/user/Music"_s));
  directories.insert(11, MakeDirectory(11, u"/home/user/Audiobooks"_s));
  directories.insert(12, MakeDirectory(12, u"/media/books"_s));
  directories.insert(13, MakeDirectory(13, u"/not/in/a/collection"_s));

  EXPECT_EQ(QSet<int>({ 10, 13 }), CollectionList::DirectoryIds(music_and_audiobooks_, 1, directories));
  EXPECT_EQ(QSet<int>({ 11, 12 }), CollectionList::DirectoryIds(music_and_audiobooks_, 2, directories));
  EXPECT_EQ(QSet<int>({ 10, 11, 12, 13 }), CollectionList::DirectoryIds(music_and_audiobooks_, CollectionList::kAllCollectionsId, directories));
  EXPECT_TRUE(CollectionList::DirectoryIds(music_and_audiobooks_, 7, directories).isEmpty());

}

TEST_F(CollectionListTest, NewIdsAndNames) {

  EXPECT_EQ(3, CollectionList::NextId(music_and_audiobooks_));
  EXPECT_EQ(CollectionList::kDefaultCollectionId, CollectionList::NextId(CollectionList::ItemList()));

  EXPECT_TRUE(CollectionList::NameInUse(music_and_audiobooks_, u"audiobooks "_s));
  EXPECT_FALSE(CollectionList::NameInUse(music_and_audiobooks_, u"Audiobooks"_s, 2));
  EXPECT_FALSE(CollectionList::NameInUse(music_and_audiobooks_, u"Podcasts"_s));

}

TEST_F(CollectionListTest, CurrentCollectionIsKept) {

  CollectionList::Save(music_and_audiobooks_);

  {
    CollectionList collection_list;
    EXPECT_EQ(1, collection_list.current_id());
    EXPECT_TRUE(collection_list.ShowsOneOfSeveral());

    QSignalSpy spy(&collection_list, &CollectionList::CurrentChanged);
    collection_list.SetCurrent(2);
    ASSERT_EQ(1, spy.count());
    EXPECT_EQ(2, spy.takeFirst().at(0).toInt());
    EXPECT_TRUE(collection_list.ShowsOneOfSeveral());

    collection_list.SetCurrent(2);
    EXPECT_EQ(0, spy.count());

    collection_list.SetCurrent(CollectionList::kAllCollectionsId);
    EXPECT_EQ(CollectionList::kAllCollectionsId, collection_list.current_id());
    EXPECT_FALSE(collection_list.ShowsOneOfSeveral());
    EXPECT_EQ(u"All collections"_s, collection_list.name(CollectionList::kAllCollectionsId));

    collection_list.SetCurrent(2);
  }

  CollectionList collection_list;
  EXPECT_EQ(2, collection_list.current_id());
  EXPECT_EQ(u"Audiobooks"_s, collection_list.name(2));

}

TEST_F(CollectionListTest, UnknownCurrentCollectionFallsBackToTheFirst) {

  CollectionList::Save(music_and_audiobooks_);
  CollectionList::SaveCurrentId(7);
  EXPECT_EQ(1, CollectionList().current_id());

  // All collections are only shown when there are several.
  CollectionList::Save({ music_and_audiobooks_[1] });
  CollectionList::SaveCurrentId(CollectionList::kAllCollectionsId);
  CollectionList collection_list;
  EXPECT_EQ(2, collection_list.current_id());
  EXPECT_FALSE(collection_list.ShowsOneOfSeveral());

}

TEST_F(CollectionListTest, ReloadingTellsWhatChanged) {

  CollectionList::Save(music_and_audiobooks_);
  CollectionList::SaveCurrentId(2);

  CollectionList collection_list;
  QSignalSpy spy_changed(&collection_list, &CollectionList::Changed);
  QSignalSpy spy_current_changed(&collection_list, &CollectionList::CurrentChanged);

  collection_list.ReloadSettings();
  EXPECT_EQ(0, spy_changed.count());
  EXPECT_EQ(0, spy_current_changed.count());

  // Removing the shown collection shows the first one.
  CollectionList::Save({ music_and_audiobooks_[0], MakeItem(3, u"Podcasts"_s, { u"/podcasts"_s }) });
  collection_list.ReloadSettings();
  EXPECT_EQ(1, spy_changed.count());
  ASSERT_EQ(1, spy_current_changed.count());
  EXPECT_EQ(1, spy_current_changed.takeFirst().at(0).toInt());
  EXPECT_EQ(2, collection_list.count());
  EXPECT_EQ(u"Podcasts"_s, collection_list.items()[1].name);

}

}  // namespace
