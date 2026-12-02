/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef COLLECTIONSETTINGSPAGE_H
#define COLLECTIONSETTINGSPAGE_H

#include "config.h"

#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

#include "settingspage.h"

#include "includes/shared_ptr.h"
#include "collection/collectionlist.h"

class QModelIndex;
class QMenu;
class QAction;
class SettingsDialog;
class CollectionManager;
class CollectionBackend;
class CollectionModel;
class CollectionDirectoryModel;
class CollectionSettingsDirectoryModel;
class Ui_CollectionSettingsPage;

class CollectionSettingsPage : public SettingsPage {
  Q_OBJECT

 public:
  explicit CollectionSettingsPage(SettingsDialog *dialog, const SharedPtr<CollectionManager> collection, const SharedPtr<CollectionBackend> collection_backend, CollectionModel *collection_model, CollectionDirectoryModel *collection_directory_model, QWidget *parent = nullptr);
  ~CollectionSettingsPage() override;

  void Load() override;
  void Save() override;

  // Starts a new collection, asking for its name and its first folder, like from the collection view.
  // The collection view shows it when the settings are saved.
  void StartNewCollection();

  // The collections as edited, they're saved with the other settings.
  const CollectionList::ItemList &collections() const { return collections_; }
  int current_collection_id() const;
  void SetCurrentCollection(const int id);

  // These change the collections without asking, they return a message to show when they can't.
  QString AddCollection(const QString &name);
  QString RenameCurrentCollection(const QString &name);
  QString RemoveCurrentCollection();
  QString AddDirectoryPath(const QString &path);
  void RemoveDirectoryPath(const QString &path);
  void MoveDirectoryPath(const QString &path, const int collection_id);

 private Q_SLOTS:
  void AddDirectory();
  void RemoveDirectory();
  void CollectionIndexChanged(const int index);
  void NewCollection();
  void RenameCollection();
  void RemoveCollection();
  void UpdateMoveDirectoryMenu();
  void MoveDirectoryActionTriggered(QAction *action);

  void CurrentRowChanged(const QModelIndex &idx);
  void SongTrackingToggled();
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
  void DiskCacheEnable(const Qt::CheckState state);
#else
  void DiskCacheEnable(const int state);
#endif
  void ClearPixmapDiskCache();
  void CacheSizeUnitChanged(int index);
  void DiskCacheSizeUnitChanged(int index);
  void WriteAllSongsStatisticsToFiles();

 private:
  void UpdateIconDiskCacheSize();
  // Fills the box with the collections and shows the folders of the collection.
  void ShowCollection(const int id);
  void UpdateCollectionButtons();
  QString SelectedDirectoryPath() const;
  // Asks for the name of a new collection, then for its first folder, returns the id of the collection or -1.
  int AskForNewCollection();
  QString CollectionName(const int id) const;
  // Finishes queued folder changes, using the last saved folders rather than unsaved edits.
  void UpdatePendingDirectories();

 private:
  Ui_CollectionSettingsPage *ui_;

  const SharedPtr<CollectionManager> collection_;
  const SharedPtr<CollectionBackend> collection_backend_;
  CollectionModel *collection_model_;
  CollectionSettingsDirectoryModel *collectionsettings_directory_model_;
  CollectionDirectoryModel *collection_directory_model_;
  bool initialized_model_;

  CollectionList::ItemList collections_;
  // The collection showing its folders.
  int collection_index_;
  // A collection made from the collection view, shown there when the settings are saved.
  int new_collection_id_;
  // The ids of removed collections are not used again before the settings are saved.
  int next_collection_id_;
  QMenu *menu_move_directory_;
  QStringList saved_directory_paths_;
  QSet<QString> pending_directory_additions_;
  QSet<QString> pending_directory_removals_;
};

#endif  // COLLECTIONSETTINGSPAGE_H
