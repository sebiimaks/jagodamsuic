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

#ifndef COLLECTIONSWITCHER_H
#define COLLECTIONSWITCHER_H

#include "config.h"

#include "widgets/headerdropdown.h"
#include <QString>

class QMenu;
class QAction;
class QActionGroup;
class CollectionList;

// The dropdown with the name of the shown collection, in the header of the collection view.
// Its menu shows another collection or all collections, and has the commands to make and manage the collections.
// It's a button with a menu rather than a combo box, so the arrow keys and typing can't run the commands by accident.
class CollectionSwitcher : public HeaderDropdown {
  Q_OBJECT

 public:
  explicit CollectionSwitcher(QWidget *parent = nullptr);

  void SetCollectionList(CollectionList *collection_list);

  QAction *new_collection_action() const { return action_new_collection_; }
  QAction *manage_collections_action() const { return action_manage_collections_; }

 Q_SIGNALS:
  void NewCollectionRequested();
  void ManageCollectionsRequested();

 private Q_SLOTS:
  void Reload();
  void UpdateCurrent();
  void CollectionActionTriggered(QAction *action);

 private:
  QString CurrentName() const;

  CollectionList *collection_list_;
  QMenu *menu_;
  QActionGroup *collection_actions_;
  QAction *action_new_collection_;
  QAction *action_manage_collections_;
};

#endif  // COLLECTIONSWITCHER_H
