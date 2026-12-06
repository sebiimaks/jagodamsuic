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

#include <QMenu>
#include <QAction>
#include <QActionGroup>
#include <QList>
#include <QString>
#include <QVariant>

#include "collectionlist.h"
#include "collectionswitcher.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Buttons and menus would make a shortcut of a letter after an &, a name is shown as it is.
QString EscapeAmpersands(QString text) {

  return text.replace(u'&', u"&&"_s);

}

}  // namespace

CollectionSwitcher::CollectionSwitcher(QWidget *parent)
    : HeaderDropdown(parent),
      collection_list_(nullptr),
      menu_(new QMenu(this)),
      collection_actions_(new QActionGroup(this)),
      action_new_collection_(new QAction(tr("New collection..."), this)),
      action_manage_collections_(new QAction(tr("Manage collections..."), this)) {

  setObjectName(u"collection_switcher"_s);
  setToolTip(tr("Choose the collection to show"));
  setMenu(menu_);

  collection_actions_->setExclusive(true);
  QObject::connect(collection_actions_, &QActionGroup::triggered, this, &CollectionSwitcher::CollectionActionTriggered);
  QObject::connect(action_new_collection_, &QAction::triggered, this, &CollectionSwitcher::NewCollectionRequested);
  QObject::connect(action_manage_collections_, &QAction::triggered, this, &CollectionSwitcher::ManageCollectionsRequested);

  Reload();

}

void CollectionSwitcher::SetCollectionList(CollectionList *collection_list) {

  if (collection_list_) {
    QObject::disconnect(collection_list_, nullptr, this, nullptr);
  }

  collection_list_ = collection_list;

  if (collection_list_) {
    QObject::connect(collection_list_, &CollectionList::Changed, this, &CollectionSwitcher::Reload);
    QObject::connect(collection_list_, &CollectionList::CurrentChanged, this, &CollectionSwitcher::UpdateCurrent);
  }

  Reload();

}

void CollectionSwitcher::Reload() {

  // The actions of the collections are made again, the commands are kept.
  const QList<QAction*> collection_actions = collection_actions_->actions();
  for (QAction *action : collection_actions) {
    collection_actions_->removeAction(action);
    delete action;
  }
  menu_->clear();

  if (collection_list_) {
    const auto add_collection_action = [this](const QString &text, const int id) {
      QAction *action = new QAction(EscapeAmpersands(text), collection_actions_);
      action->setCheckable(true);
      action->setData(id);
      collection_actions_->addAction(action);
      menu_->addAction(action);
    };
    for (const CollectionList::Item &item : collection_list_->items()) {
      add_collection_action(item.name, item.id);
    }
    if (collection_list_->count() > 1) {
      add_collection_action(collection_list_->name(CollectionList::kAllCollectionsId), CollectionList::kAllCollectionsId);
    }
    menu_->addSeparator();
  }

  menu_->addAction(action_new_collection_);
  menu_->addAction(action_manage_collections_);

  UpdateCurrent();

}

void CollectionSwitcher::UpdateCurrent() {

  const int current_id = collection_list_ ? collection_list_->current_id() : -1;
  const QList<QAction*> collection_actions = collection_actions_->actions();
  for (QAction *action : collection_actions) {
    action->setChecked(action->data().toInt() == current_id);
  }

  const QString name = CurrentName();
  SetLabel(name);
  setAccessibleName(name.isEmpty() ? tr("Collection") : tr("Collection: %1").arg(name));

  updateGeometry();
  update();

}

void CollectionSwitcher::CollectionActionTriggered(QAction *action) {

  if (!collection_list_ || !action) return;

  collection_list_->SetCurrent(action->data().toInt());
  // The current collection can stay the same, then its action is checked again.
  UpdateCurrent();

}

QString CollectionSwitcher::CurrentName() const {

  return collection_list_ ? collection_list_->name(collection_list_->current_id()) : QString();

}
