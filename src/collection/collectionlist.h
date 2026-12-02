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

#ifndef COLLECTIONLIST_H
#define COLLECTIONLIST_H

#include "config.h"

#include <QObject>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

#include "collectiondirectory.h"

// The collections, like music and audiobooks, each a name and the folders of the collection.
// The songs of all folders are in the same collection database, a collection only decides which of them the collection view shows.
// They're kept in the settings, so the database stays the same, a folder of the database which no collection has belongs to the first collection.
class CollectionList : public QObject {
  Q_OBJECT

 public:
  explicit CollectionList(QObject *parent = nullptr);

  struct Item {
    int id = -1;
    QString name;
    QStringList paths;

    bool operator==(const Item &other) const { return id == other.id && name == other.name && paths == other.paths; }
    bool operator!=(const Item &other) const { return !(*this == other); }
  };
  using ItemList = QList<Item>;

  // The id of the entry showing the songs of all collections.
  static constexpr int kAllCollectionsId = 0;
  // The id of the collection there is when none were made.
  static constexpr int kDefaultCollectionId = 1;

  static QString DefaultCollectionName();

  // Reads the collections from the settings, there's always at least one.
  // A folder in more than one collection is only kept in the first.
  static ItemList Load();
  static void Save(const ItemList &items);
  static int LoadCurrentId();
  static void SaveCurrentId(const int id);

  static int IndexOfId(const ItemList &items, const int id);
  // Whether the path is the folder, or a path in it.
  static bool IsPathInFolder(const QString &path, const QString &folder);
  // The collection the folder belongs to, the first collection when no collection has it.
  static int IdForPath(const ItemList &items, const QString &path);
  // Returns the folder of a collection which is the path, contains it or is in it, or an empty string.
  // The collection of the folder is put in collection_id.
  static QString OverlappingPath(const ItemList &items, const QString &path, int *collection_id = nullptr);
  // The ids of the directories of the collection, of all directories for all collections.
  static QSet<int> DirectoryIds(const ItemList &items, const int id, const QMap<int, CollectionDirectory> &directories);
  static int NextId(const ItemList &items);
  // Whether the name is already used by another collection than the one with the id, ignoring the case.
  static bool NameInUse(const ItemList &items, const QString &name, const int id = -1);

  const ItemList &items() const { return items_; }
  int count() const { return static_cast<int>(items_.count()); }
  QString name(const int id) const;
  int current_id() const { return current_id_; }
  // Whether one collection of several is shown, so the songs of the other collections are hidden.
  bool ShowsOneOfSeveral() const { return items_.count() > 1 && current_id_ != kAllCollectionsId; }

  // Shows the collection, or all collections for kAllCollectionsId, the choice is kept in the settings.
  void SetCurrent(const int id);

  void ReloadSettings();

 Q_SIGNALS:
  // The collections or their folders changed.
  void Changed();
  void CurrentChanged(const int id);

 private:
  // The id itself when it can be shown, otherwise the first collection.
  int ValidCurrentId(const int id) const;

  ItemList items_;
  int current_id_;
};

#endif  // COLLECTIONLIST_H
