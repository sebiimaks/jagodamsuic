/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QComboBox>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QElapsedTimer>
#include <QCoreApplication>
#include <QEventLoop>
#include <QSignalSpy>

#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "core/musicstorage.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "collection/collectiondirectorymodel.h"
#include "constants/collectionsettings.h"
#include "settings/collectionsettingspage.h"
#include "collection/collectionlist.h"

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;
using namespace CollectionSettings;

namespace {

class CollectionSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings().remove(QLatin1String(kSettingsGroup));
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    model_ = make_unique<CollectionModel>(backend_, nullptr);
    directory_model_ = make_unique<CollectionDirectoryModel>(backend_);
    page_ = make_unique<CollectionSettingsPage>(nullptr, nullptr, backend_, &*model_, &*directory_model_);
  }

  void TearDown() override {
    page_.reset();
    Settings().remove(QLatin1String(kSettingsGroup));
  }

  static void SaveCacheSizes(const int cache_size, const CacheSizeUnit cache_size_unit, const int disk_cache_size, const CacheSizeUnit disk_cache_size_unit) {
    Settings s;
    s.beginGroup(QLatin1String(kSettingsGroup));
    s.setValue(QLatin1String(kSettingsCacheSize), cache_size);
    s.setValue(QLatin1String(kSettingsCacheSizeUnit), static_cast<int>(cache_size_unit));
    s.setValue(QLatin1String(kSettingsDiskCacheSize), disk_cache_size);
    s.setValue(QLatin1String(kSettingsDiskCacheSizeUnit), static_cast<int>(disk_cache_size_unit));
    s.endGroup();
  }

  // Waits for the folders of the collection database, they're added and removed in a queued call.
  bool WaitForDirectories(const QStringList &paths) const {
    QElapsedTimer timer;
    timer.start();
    while (directory_model_->paths() != paths && timer.elapsed() < 10000) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return directory_model_->paths() == paths;
  }

  static CollectionList::Item MakeItem(const int id, const QString &name, const QStringList &paths) {
    CollectionList::Item item;
    item.id = id;
    item.name = name;
    item.paths = paths;
    return item;
  }

  QSpinBox *SpinBox(const QString &name) const { return page_->findChild<QSpinBox*>(name); }
  QComboBox *ComboBox(const QString &name) const { return page_->findChild<QComboBox*>(name); }

  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> backend_;
  std::unique_ptr<CollectionModel> model_;
  std::unique_ptr<CollectionDirectoryModel> directory_model_;
  std::unique_ptr<CollectionSettingsPage> page_;
};

// Regression test: the size was set before the unit, so when the unit shown was still GB from a cancelled change, the size in MB was limited to the maximum for GB.
TEST_F(CollectionSettingsPageTest, LoadingAfterCancelledUnitChangeKeepsDiskCacheSize) {

  SaveCacheSizes(160, CacheSizeUnit::MB, 360, CacheSizeUnit::MB);
  page_->Load();

  QSpinBox *spinbox_disk_cache_size = SpinBox(u"spinbox_disk_cache_size"_s);
  QComboBox *combobox_disk_cache_size = ComboBox(u"combobox_disk_cache_size"_s);
  ASSERT_NE(nullptr, spinbox_disk_cache_size);
  ASSERT_NE(nullptr, combobox_disk_cache_size);
  ASSERT_EQ(360, spinbox_disk_cache_size->value());

  // Changed to GB, then cancelled, which loads the settings again.
  combobox_disk_cache_size->setCurrentIndex(combobox_disk_cache_size->findData(static_cast<int>(CacheSizeUnit::GB)));
  page_->Load();

  EXPECT_EQ(static_cast<int>(CacheSizeUnit::MB), combobox_disk_cache_size->currentData().toInt());
  EXPECT_EQ(360, spinbox_disk_cache_size->value());

}

// Regression test: the maximum was only set when the unit changed, so with KB, which is the first unit, the size was limited to the maximum set in the user interface.
TEST_F(CollectionSettingsPageTest, LoadingLargeSizeInKBKeepsSize) {

  SaveCacheSizes(2000000, CacheSizeUnit::KB, 3000000, CacheSizeUnit::KB);
  page_->Load();

  QSpinBox *spinbox_cache_size = SpinBox(u"spinbox_cache_size"_s);
  QSpinBox *spinbox_disk_cache_size = SpinBox(u"spinbox_disk_cache_size"_s);
  ASSERT_NE(nullptr, spinbox_cache_size);
  ASSERT_NE(nullptr, spinbox_disk_cache_size);
  EXPECT_EQ(2000000, spinbox_cache_size->value());
  EXPECT_EQ(3000000, spinbox_disk_cache_size->value());

}


TEST_F(CollectionSettingsPageTest, RemovedDirectoryRowMatchesStorage) {

  backend_->AddDirectory(u"/music"_s);
  backend_->AddDirectory(u"/books"_s);
  ASSERT_EQ(2, directory_model_->rowCount());
  const CollectionDirectory first = directory_model_->directories().first();
  ASSERT_EQ(u"/music"_s, first.path);

  // An open organize dialog can request a destination during either signal.
  QStringList before;
  QStringList after;
  QObject observer;
  const auto read_storage = [this](QStringList &paths) {
    for (int row = 0; row < directory_model_->rowCount(); ++row) {
      const QModelIndex index = directory_model_->index(row, 0);
      const SharedPtr<MusicStorage> storage = index.data(MusicStorage::Role_Storage).value<SharedPtr<MusicStorage>>();
      ASSERT_TRUE(storage);
      EXPECT_EQ(storage, index.data(MusicStorage::Role_StorageForceConnect).value<SharedPtr<MusicStorage>>());
      EXPECT_EQ(index.data().toString(), storage->LocalPath());
      paths << storage->LocalPath();
    }
  };
  QObject::connect(&*directory_model_, &QAbstractItemModel::rowsAboutToBeRemoved, &observer, [&]() { read_storage(before); });
  QObject::connect(&*directory_model_, &QAbstractItemModel::rowsRemoved, &observer, [&]() { read_storage(after); });

  backend_->RemoveDirectory(first);
  EXPECT_EQ(QStringList({u"/music"_s, u"/books"_s}), before);
  EXPECT_EQ(QStringList({u"/books"_s}), after);

}

TEST_F(CollectionSettingsPageTest, NewCollectionWithAFolderIsSaved) {

  backend_->AddDirectory(u"/music"_s);
  page_->Load();
  ASSERT_EQ(1, page_->collections().count());
  EXPECT_EQ(QStringList() << u"/music"_s, page_->collections().first().paths);

  EXPECT_EQ(QString(), page_->AddCollection(u"Audiobooks"_s));
  const int books_id = page_->current_collection_id();
  EXPECT_NE(page_->collections().first().id, books_id);
  EXPECT_EQ(QString(), page_->AddDirectoryPath(u"/books"_s));
  page_->Save();

  EXPECT_TRUE(WaitForDirectories(QStringList() << u"/music"_s << u"/books"_s));
  const CollectionList::ItemList collections = CollectionList::Load();
  ASSERT_EQ(2, collections.count());
  EXPECT_EQ(QStringList() << u"/music"_s, collections[0].paths);
  EXPECT_EQ(MakeItem(books_id, u"Audiobooks"_s, QStringList() << u"/books"_s), collections[1]);

}

TEST_F(CollectionSettingsPageTest, MovedFolderStaysInTheDatabase) {

  backend_->AddDirectory(u"/music/a"_s);
  backend_->AddDirectory(u"/music/b"_s);
  page_->Load();
  ASSERT_EQ(QString(), page_->AddCollection(u"Other"_s));
  const int other_id = page_->current_collection_id();

  page_->SetCurrentCollection(page_->collections().first().id);
  page_->MoveDirectoryPath(u"/music/b"_s, other_id);
  EXPECT_EQ(QStringList() << u"/music/a"_s, page_->collections()[0].paths);
  EXPECT_EQ(QStringList() << u"/music/b"_s, page_->collections()[1].paths);
  page_->Save();

  // Nothing is removed, so the songs and their play counts stay.
  QCoreApplication::processEvents();
  EXPECT_TRUE(WaitForDirectories(QStringList() << u"/music/a"_s << u"/music/b"_s));
  EXPECT_EQ(QStringList() << u"/music/b"_s, CollectionList::Load()[1].paths);

}

TEST_F(CollectionSettingsPageTest, ReopeningKeepsPendingFolderInItsCollection) {

  backend_->AddDirectory(u"/music"_s);
  page_->Load();
  ASSERT_EQ(QString(), page_->AddCollection(u"Books"_s));
  const int books_id = page_->current_collection_id();
  ASSERT_EQ(QString(), page_->AddDirectoryPath(u"/books"_s));
  page_->Save();

  // Reopen before the queued addition reaches the directory model.
  page_->Load();
  ASSERT_EQ(2, page_->collections().count());
  EXPECT_EQ(QStringList({u"/books"_s}), page_->collections()[1].paths);
  ASSERT_TRUE(WaitForDirectories(QStringList({u"/music"_s, u"/books"_s})));

  QSignalSpy removed(backend_.get(), &CollectionBackend::DirectoryDeleted);
  page_->SetCurrentCollection(books_id);
  ASSERT_EQ(QString(), page_->RenameCurrentCollection(u"Audiobooks"_s));
  page_->Save();
  QCoreApplication::processEvents();
  EXPECT_EQ(0, removed.count());
  EXPECT_EQ(QStringList({u"/music"_s, u"/books"_s}), directory_model_->paths());
  EXPECT_EQ(QStringList({u"/books"_s}), CollectionList::Load()[1].paths);

}

TEST_F(CollectionSettingsPageTest, ReopeningDoesNotRestorePendingRemoval) {

  backend_->AddDirectory(u"/music"_s);
  backend_->AddDirectory(u"/books"_s);
  page_->Load();
  page_->RemoveDirectoryPath(u"/books"_s);
  page_->Save();

  page_->Load();
  EXPECT_EQ(QStringList({u"/music"_s}), page_->collections().first().paths);
  // Applying again before removal finishes must not bring the folder back.
  page_->Save();
  ASSERT_TRUE(WaitForDirectories(QStringList({u"/music"_s})));
  page_->Load();
  EXPECT_EQ(QStringList({u"/music"_s}), page_->collections().first().paths);
  EXPECT_EQ(QStringList({u"/music"_s}), CollectionList::Load().first().paths);

}

TEST_F(CollectionSettingsPageTest, RemovingPendingFolderFinishesAfterItsAddition) {

  backend_->AddDirectory(u"/music"_s);
  page_->Load();
  ASSERT_EQ(QString(), page_->AddDirectoryPath(u"/books"_s));
  page_->Save();
  page_->RemoveDirectoryPath(u"/books"_s);
  page_->Save();
  page_->Load();
  EXPECT_EQ(QStringList({u"/music"_s}), page_->collections().first().paths);

  // Deliver the addition before waiting for its compensating removal.
  QCoreApplication::processEvents();
  ASSERT_TRUE(WaitForDirectories(QStringList({u"/music"_s})));
  page_->Load();
  EXPECT_EQ(QStringList({u"/music"_s}), page_->collections().first().paths);

}

TEST_F(CollectionSettingsPageTest, CancellingUnsavedRemovalKeepsPendingAddition) {

  backend_->AddDirectory(u"/music"_s);
  page_->Load();
  ASSERT_EQ(QString(), page_->AddCollection(u"Books"_s));
  ASSERT_EQ(QString(), page_->AddDirectoryPath(u"/books"_s));
  page_->Save();
  page_->RemoveDirectoryPath(u"/books"_s);

  // The saved addition completes while an unsaved removal is being edited.
  QSignalSpy removed(backend_.get(), &CollectionBackend::DirectoryDeleted);
  ASSERT_TRUE(WaitForDirectories(QStringList({u"/music"_s, u"/books"_s})));
  page_->Reject();
  page_->Load();
  EXPECT_EQ(QStringList({u"/books"_s}), page_->collections()[1].paths);
  QCoreApplication::processEvents();
  EXPECT_EQ(0, removed.count());
  EXPECT_EQ(QStringList({u"/music"_s, u"/books"_s}), directory_model_->paths());

}

TEST_F(CollectionSettingsPageTest, MovingPendingFolderKeepsItsSavedOwner) {

  backend_->AddDirectory(u"/music"_s);
  page_->Load();
  ASSERT_EQ(QString(), page_->AddCollection(u"Books"_s));
  ASSERT_EQ(QString(), page_->AddDirectoryPath(u"/books"_s));
  page_->Save();
  const int music_id = page_->collections().first().id;
  page_->MoveDirectoryPath(u"/books"_s, music_id);
  page_->Save();
  page_->Load();
  EXPECT_EQ(QStringList({u"/music"_s, u"/books"_s}), page_->collections().first().paths);
  EXPECT_TRUE(page_->collections()[1].paths.isEmpty());

  QSignalSpy removed(backend_.get(), &CollectionBackend::DirectoryDeleted);
  ASSERT_TRUE(WaitForDirectories(QStringList({u"/music"_s, u"/books"_s})));
  page_->Save();
  QCoreApplication::processEvents();
  EXPECT_EQ(0, removed.count());
  EXPECT_EQ(QStringList({u"/music"_s, u"/books"_s}), CollectionList::Load().first().paths);

}

TEST_F(CollectionSettingsPageTest, ReaddingFolderWaitsForPendingRemoval) {

  backend_->AddDirectory(u"/music"_s);
  page_->Load();
  page_->RemoveDirectoryPath(u"/music"_s);
  page_->Save();
  ASSERT_EQ(QString(), page_->AddDirectoryPath(u"/music"_s));
  page_->Save();
  page_->Load();
  EXPECT_EQ(QStringList({u"/music"_s}), page_->collections().first().paths);

  QCoreApplication::processEvents();
  ASSERT_TRUE(WaitForDirectories(QStringList({u"/music"_s})));
  page_->Load();
  EXPECT_EQ(QStringList({u"/music"_s}), page_->collections().first().paths);

}

TEST_F(CollectionSettingsPageTest, CompletedAdditionDoesNotPreserveAnExternallyRemovedFolder) {

  page_->Load();
  ASSERT_EQ(QString(), page_->AddDirectoryPath(u"/music"_s));
  page_->Save();
  ASSERT_TRUE(WaitForDirectories(QStringList({u"/music"_s})));
  ASSERT_EQ(1, directory_model_->directories().count());
  const CollectionDirectory directory = directory_model_->directories().first();
  backend_->RemoveDirectory(directory);

  page_->Load();
  EXPECT_TRUE(page_->collections().first().paths.isEmpty());
  page_->Save();
  QCoreApplication::processEvents();
  EXPECT_TRUE(directory_model_->paths().isEmpty());

}

TEST_F(CollectionSettingsPageTest, RemovedCollectionTakesItsFolders) {

  backend_->AddDirectory(u"/music"_s);
  backend_->AddDirectory(u"/books"_s);
  CollectionList::Save(CollectionList::ItemList() << MakeItem(1, u"Music"_s, QStringList() << u"/music"_s) << MakeItem(2, u"Audiobooks"_s, QStringList() << u"/books"_s));
  CollectionList::SaveCurrentId(2);

  // The page shows the collection shown in the collection view.
  page_->Load();
  EXPECT_EQ(2, page_->current_collection_id());

  EXPECT_EQ(QString(), page_->RemoveCurrentCollection());
  EXPECT_EQ(1, page_->current_collection_id());
  EXPECT_FALSE(page_->RemoveCurrentCollection().isEmpty());
  page_->Save();

  EXPECT_TRUE(WaitForDirectories(QStringList() << u"/music"_s));
  ASSERT_EQ(1, CollectionList::Load().count());
  // The removed collection is not shown anymore.
  EXPECT_EQ(1, CollectionList::LoadCurrentId());

}

TEST_F(CollectionSettingsPageTest, FoldersCantBeInsideOneAnother) {

  page_->Load();
  EXPECT_EQ(QString(), page_->AddDirectoryPath(u"/music"_s));
  ASSERT_EQ(QString(), page_->AddCollection(u"Other"_s));

  EXPECT_FALSE(page_->AddDirectoryPath(u"/music"_s).isEmpty());
  EXPECT_FALSE(page_->AddDirectoryPath(u"/music/jazz"_s).isEmpty());
  EXPECT_FALSE(page_->AddDirectoryPath(u"/"_s).isEmpty());
  EXPECT_TRUE(page_->collections()[1].paths.isEmpty());

  EXPECT_EQ(QString(), page_->AddDirectoryPath(u"/music2"_s));
  EXPECT_EQ(QStringList() << u"/music2"_s, page_->collections()[1].paths);

}

TEST_F(CollectionSettingsPageTest, CollectionsNeedDifferentNames) {

  page_->Load();
  const QString default_name = page_->collections().first().name;

  EXPECT_FALSE(page_->AddCollection(u"  "_s).isEmpty());
  EXPECT_FALSE(page_->AddCollection(default_name.toUpper()).isEmpty());
  EXPECT_EQ(QString(), page_->AddCollection(u"Books"_s));
  EXPECT_FALSE(page_->RenameCurrentCollection(default_name).isEmpty());
  EXPECT_EQ(QString(), page_->RenameCurrentCollection(u"Audiobooks"_s));
  EXPECT_EQ(QString(), page_->RenameCurrentCollection(u"audiobooks"_s));
  EXPECT_EQ(2, page_->collections().count());
  EXPECT_EQ(u"audiobooks"_s, page_->collections()[1].name);

}

}  // namespace
