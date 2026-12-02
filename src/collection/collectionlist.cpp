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

#include <algorithm>

#include <QObject>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>

#include "core/settings.h"
#include "constants/collectionsettings.h"
#include "collectiondirectory.h"
#include "collectionlist.h"

using namespace Qt::Literals::StringLiterals;

CollectionList::CollectionList(QObject *parent)
    : QObject(parent),
      items_(Load()),
      current_id_(kDefaultCollectionId) {

  current_id_ = ValidCurrentId(LoadCurrentId());

}

QString CollectionList::DefaultCollectionName() {
  return tr("Music");
}

CollectionList::ItemList CollectionList::Load() {

  ItemList collection_items;
  QSet<int> ids;
  QSet<QString> used_paths;

  Settings s;
  s.beginGroup(CollectionSettings::kSettingsGroup);
  const int size = s.beginReadArray(CollectionSettings::kCollections);
  for (int i = 0; i < size; ++i) {
    s.setArrayIndex(i);
    Item item;
    item.id = s.value(CollectionSettings::kCollectionId, -1).toInt();
    if (item.id <= kAllCollectionsId || ids.contains(item.id)) continue;
    item.name = s.value(CollectionSettings::kCollectionName).toString().trimmed();
    if (item.name.isEmpty()) {
      item.name = tr("Collection %1").arg(item.id);
    }
    const QStringList item_paths = s.value(CollectionSettings::kCollectionPaths).toStringList();
    for (const QString &path : item_paths) {
      if (path.isEmpty() || used_paths.contains(path)) continue;
      item.paths << path;
      used_paths.insert(path);
    }
    ids.insert(item.id);
    collection_items << item;
  }
  s.endArray();
  s.endGroup();

  if (collection_items.isEmpty()) {
    Item item;
    item.id = kDefaultCollectionId;
    item.name = DefaultCollectionName();
    collection_items << item;
  }

  return collection_items;

}

void CollectionList::Save(const ItemList &collection_items) {

  Settings s;
  s.beginGroup(CollectionSettings::kSettingsGroup);
  // Removed first, so the entries of a longer list from before don't stay.
  s.remove(QLatin1String(CollectionSettings::kCollections));
  s.beginWriteArray(CollectionSettings::kCollections, static_cast<int>(collection_items.count()));
  for (int i = 0; i < collection_items.count(); ++i) {
    s.setArrayIndex(i);
    s.setValue(CollectionSettings::kCollectionId, collection_items[i].id);
    s.setValue(CollectionSettings::kCollectionName, collection_items[i].name);
    s.setValue(CollectionSettings::kCollectionPaths, collection_items[i].paths);
  }
  s.endArray();
  s.endGroup();

}

int CollectionList::LoadCurrentId() {

  Settings s;
  s.beginGroup(CollectionSettings::kSettingsGroup);
  const int id = s.value(CollectionSettings::kCurrentCollection, kDefaultCollectionId).toInt();
  s.endGroup();

  return id;

}

void CollectionList::SaveCurrentId(const int id) {

  Settings s;
  s.beginGroup(CollectionSettings::kSettingsGroup);
  s.setValue(CollectionSettings::kCurrentCollection, id);
  s.endGroup();

}

bool CollectionList::IsPathInFolder(const QString &path, const QString &folder) {

  if (path == folder) return true;
  return path.startsWith(folder.endsWith(u'/') ? folder : folder + u'/');

}

int CollectionList::IndexOfId(const ItemList &collection_items, const int id) {

  for (int i = 0; i < collection_items.count(); ++i) {
    if (collection_items[i].id == id) return i;
  }

  return -1;

}

int CollectionList::IdForPath(const ItemList &collection_items, const QString &path) {

  if (collection_items.isEmpty()) return -1;

  for (const Item &item : collection_items) {
    if (item.paths.contains(path)) return item.id;
  }

  return collection_items.first().id;

}

QString CollectionList::OverlappingPath(const ItemList &collection_items, const QString &path, int *collection_id) {

  for (const Item &item : collection_items) {
    for (const QString &folder : item.paths) {
      if (IsPathInFolder(path, folder) || IsPathInFolder(folder, path)) {
        if (collection_id) *collection_id = item.id;
        return folder;
      }
    }
  }

  if (collection_id) *collection_id = -1;
  return QString();

}

QSet<int> CollectionList::DirectoryIds(const ItemList &collection_items, const int id, const QMap<int, CollectionDirectory> &directories) {

  QSet<int> directory_ids;
  for (const CollectionDirectory &directory : directories) {
    if (id == kAllCollectionsId || IdForPath(collection_items, directory.path) == id) {
      directory_ids.insert(directory.id);
    }
  }

  return directory_ids;

}

int CollectionList::NextId(const ItemList &collection_items) {

  int id = kDefaultCollectionId;
  for (const Item &item : collection_items) {
    id = std::max(id, item.id + 1);
  }

  return id;

}

bool CollectionList::NameInUse(const ItemList &collection_items, const QString &collection_name, const int id) {

  return std::any_of(collection_items.begin(), collection_items.end(), [&collection_name, id](const Item &item) { return item.id != id && item.name.compare(collection_name.trimmed(), Qt::CaseInsensitive) == 0; });

}

QString CollectionList::name(const int id) const {

  if (id == kAllCollectionsId) return tr("All collections");

  const int index = IndexOfId(items_, id);
  return index == -1 ? QString() : items_[index].name;

}

int CollectionList::ValidCurrentId(const int id) const {

  if (id == kAllCollectionsId && items_.count() > 1) return id;
  if (IndexOfId(items_, id) != -1) return id;

  return items_.isEmpty() ? kDefaultCollectionId : items_.first().id;

}

void CollectionList::SetCurrent(const int id) {

  const int current_id = ValidCurrentId(id);
  if (current_id == current_id_) return;

  current_id_ = current_id;
  SaveCurrentId(current_id_);

  Q_EMIT CurrentChanged(current_id_);

}

void CollectionList::ReloadSettings() {

  const ItemList collection_items = Load();
  const bool items_changed = collection_items != items_;
  items_ = collection_items;

  const int current_id = ValidCurrentId(LoadCurrentId());
  const bool current_changed = current_id != current_id_;
  current_id_ = current_id;

  if (items_changed) Q_EMIT Changed();
  if (current_changed) Q_EMIT CurrentChanged(current_id_);

}
