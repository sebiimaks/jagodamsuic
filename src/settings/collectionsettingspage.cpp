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

#include "config.h"

#include <algorithm>
#include <utility>
#include <limits>

#include <QAbstractItemModel>
#include <QItemSelectionModel>
#include <QString>
#include <QStringList>
#include <QStorageInfo>
#include <QFileInfo>
#include <QDir>
#include <QFileDialog>
#include <QCheckBox>
#include <QLineEdit>
#include <QListView>
#include <QPushButton>
#include <QComboBox>
#include <QGroupBox>
#include <QLabel>
#include <QRadioButton>
#include <QSpinBox>
#include <QSettings>
#include <QMessageBox>
#include <QInputDialog>
#include <QSignalBlocker>
#include <QMenu>
#include <QAction>

#include "constants/filesystemconstants.h"
#include "core/iconloader.h"
#include "core/standardpaths.h"
#include "core/settings.h"
#include "utilities/strutils.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "collection/collectiondirectory.h"
#include "collection/collectiondirectorymodel.h"
#include "collection/collectionlist.h"
#include "collectionsettingspage.h"
#include "collectionsettingsdirectorymodel.h"
#include "playlist/playlistdelegates.h"
#include "settings/settingsdialog.h"
#include "settings/settingspage.h"
#include "constants/collectionsettings.h"
#include "ui_collectionsettingspage.h"

using namespace Qt::Literals::StringLiterals;
using namespace CollectionSettings;

CollectionSettingsPage::CollectionSettingsPage(SettingsDialog *dialog,
                                               const SharedPtr<CollectionManager> collection,
                                               const SharedPtr<CollectionBackend> collection_backend,
                                               CollectionModel *collection_model,
                                               CollectionDirectoryModel *collection_directory_model,
                                               QWidget *parent)
    : SettingsPage(dialog, parent),
      ui_(new Ui_CollectionSettingsPage),
      collection_(collection),
      collection_backend_(collection_backend),
      collection_model_(collection_model),
      collectionsettings_directory_model_(new CollectionSettingsDirectoryModel(this)),
      collection_directory_model_(collection_directory_model),
      initialized_model_(false),
      collection_index_(0),
      new_collection_id_(-1),
      next_collection_id_(CollectionList::kDefaultCollectionId),
      menu_move_directory_(new QMenu(this)) {

  ui_->setupUi(this);
  ui_->list->setItemDelegate(new NativeSeparatorsDelegate(this));

  setWindowIcon(IconLoader::Load(u"library-music"_s, true, 0, 32));
  ui_->add_directory->setIcon(IconLoader::Load(u"document-open-folder"_s));

  ui_->combobox_cache_size->addItem(u"KB"_s, static_cast<int>(CacheSizeUnit::KB));
  ui_->combobox_cache_size->addItem(u"MB"_s, static_cast<int>(CacheSizeUnit::MB));

  ui_->combobox_disk_cache_size->addItem(u"KB"_s, static_cast<int>(CacheSizeUnit::KB));
  ui_->combobox_disk_cache_size->addItem(u"MB"_s, static_cast<int>(CacheSizeUnit::MB));
  ui_->combobox_disk_cache_size->addItem(u"GB"_s, static_cast<int>(CacheSizeUnit::GB));

  QObject::connect(ui_->add_directory, &QPushButton::clicked, this, &CollectionSettingsPage::AddDirectory);
  QObject::connect(ui_->remove_directory, &QPushButton::clicked, this, &CollectionSettingsPage::RemoveDirectory);

  ui_->move_directory->setMenu(menu_move_directory_);
  QObject::connect(menu_move_directory_, &QMenu::aboutToShow, this, &CollectionSettingsPage::UpdateMoveDirectoryMenu);
  QObject::connect(menu_move_directory_, &QMenu::triggered, this, &CollectionSettingsPage::MoveDirectoryActionTriggered);
  QObject::connect(ui_->combobox_collection, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &CollectionSettingsPage::CollectionIndexChanged);
  QObject::connect(ui_->button_new_collection, &QPushButton::clicked, this, &CollectionSettingsPage::NewCollection);
  QObject::connect(ui_->button_rename_collection, &QPushButton::clicked, this, &CollectionSettingsPage::RenameCollection);
  QObject::connect(ui_->button_remove_collection, &QPushButton::clicked, this, &CollectionSettingsPage::RemoveCollection);
  QObject::connect(collection_directory_model_, &QAbstractItemModel::rowsInserted, this, &CollectionSettingsPage::UpdatePendingDirectories);
  QObject::connect(collection_directory_model_, &QAbstractItemModel::rowsRemoved, this, &CollectionSettingsPage::UpdatePendingDirectories);

#ifdef HAVE_SONGTRACKING
  QObject::connect(ui_->song_tracking, &QCheckBox::toggled, this, &CollectionSettingsPage::SongTrackingToggled);
#endif

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
  QObject::connect(ui_->checkbox_disk_cache, &QCheckBox::checkStateChanged, this, &CollectionSettingsPage::DiskCacheEnable);
#else
  QObject::connect(ui_->checkbox_disk_cache, &QCheckBox::stateChanged, this, &CollectionSettingsPage::DiskCacheEnable);
#endif

  QObject::connect(ui_->button_clear_disk_cache, &QPushButton::clicked, this, &CollectionSettingsPage::ClearPixmapDiskCache);

  QObject::connect(ui_->combobox_cache_size, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &CollectionSettingsPage::CacheSizeUnitChanged);
  QObject::connect(ui_->combobox_disk_cache_size, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &CollectionSettingsPage::DiskCacheSizeUnitChanged);

  QObject::connect(ui_->button_save_stats, &QPushButton::clicked, this, &CollectionSettingsPage::WriteAllSongsStatisticsToFiles);

#ifndef HAVE_SONGTRACKING
  ui_->song_tracking->hide();
#endif

#ifndef HAVE_EBUR128
  ui_->song_ebur128_loudness_analysis->hide();
#endif

}

CollectionSettingsPage::~CollectionSettingsPage() { delete ui_; }

void CollectionSettingsPage::Load() {

  if (!initialized_model_) {
    if (ui_->list->selectionModel()) {
      QObject::disconnect(ui_->list->selectionModel(), &QItemSelectionModel::currentRowChanged, this, &CollectionSettingsPage::CurrentRowChanged);
    }

    ui_->list->setModel(collectionsettings_directory_model_);
    initialized_model_ = true;

    QObject::connect(ui_->list->selectionModel(), &QItemSelectionModel::currentRowChanged, this, &CollectionSettingsPage::CurrentRowChanged);
  }

  // The collections have the folders of the collection database, a folder no collection has belongs to the first collection.
  const QStringList database_paths = collection_directory_model_->paths();
  collections_ = CollectionList::Load();
  for (CollectionList::Item &item : collections_) {
    QStringList item_paths;
    for (const QString &path : std::as_const(item.paths)) {
      // A saved folder can still be waiting for its database update when the dialog is reopened.
      if (database_paths.contains(path) || pending_directory_additions_.contains(path) || pending_directory_removals_.contains(path)) item_paths << path;
    }
    item.paths = item_paths;
  }
  for (const QString &path : database_paths) {
    if (pending_directory_removals_.contains(path)) continue;
    if (std::none_of(collections_.begin(), collections_.end(), [&path](const CollectionList::Item &item) { return item.paths.contains(path); })) {
      collections_.first().paths << path;
    }
  }
  new_collection_id_ = -1;
  next_collection_id_ = CollectionList::NextId(collections_);

  // The page shows the collection shown in the collection view.
  ShowCollection(collection_ ? collection_->collection_list()->current_id() : CollectionList::LoadCurrentId());

  Settings s;

  s.beginGroup(kSettingsGroup);

  ui_->startup_scan->setChecked(s.value(kStartupScan, kDefaultStartupScan).toBool());
  ui_->monitor->setChecked(s.value(kMonitor, kDefaultMonitor).toBool());
  ui_->song_tracking->setChecked(s.value(kSongTracking, kDefaultSongTracking).toBool());
  ui_->mark_songs_unavailable->setChecked(ui_->song_tracking->isChecked() ? true : s.value(kMarkSongsUnavailable, kDefaultMarkSongsUnavailable).toBool());
  ui_->song_ebur128_loudness_analysis->setChecked(s.value(kSongENUR128LoudnessAnalysis, kDefaultSongENUR128LoudnessAnalysis).toBool());
  ui_->expire_unavailable_songs_days->setValue(s.value(kExpireUnavailableSongs, kDefaultExpireUnavailableSongs).toInt());

  QStringList filters = s.value(kCoverArtPatterns, QStringList() << u"front"_s << u"cover"_s).toStringList();
  ui_->cover_art_patterns->setText(filters.join(u','));

  ui_->auto_open->setChecked(s.value(kAutoOpen, kDefaultAutoOpen).toBool());
  ui_->show_dividers->setChecked(s.value(kShowDividers, kDefaultShowDividers).toBool());
  ui_->pretty_covers->setChecked(s.value(kPrettyCovers, kDefaultPrettyCovers).toBool());
  ui_->various_artists->setChecked(s.value(kVariousArtists, kDefaultVariousArtists).toBool());
  ui_->checkbox_skip_articles_for_artists->setChecked(s.value(kSkipArticlesForArtists, kDefaultSkipArticlesForArtists).toBool());
  ui_->checkbox_skip_articles_for_albums->setChecked(s.value(kSkipArticlesForAlbums, kDefaultSkipArticlesForAlbums).toBool());
  ui_->checkbox_use_sort_tags->setChecked(s.value(kUseSortTags, kDefaultUseSortTags).toBool());

  ui_->combobox_cache_size->setCurrentIndex(ui_->combobox_cache_size->findData(s.value(kSettingsCacheSizeUnit, static_cast<int>(kDefaultSettingsCacheSizeUnit)).toInt()));
  CacheSizeUnitChanged(ui_->combobox_cache_size->currentIndex());
  ui_->spinbox_cache_size->setValue(s.value(kSettingsCacheSize, kSettingsCacheSizeDefault).toInt());
  ui_->checkbox_disk_cache->setChecked(s.value(kSettingsDiskCacheEnable, kDefaultSettingsDiskCacheEnable).toBool());
  ui_->combobox_disk_cache_size->setCurrentIndex(ui_->combobox_disk_cache_size->findData(s.value(kSettingsDiskCacheSizeUnit, static_cast<int>(kDefaultSettingsDiskCacheSizeUnit)).toInt()));
  DiskCacheSizeUnitChanged(ui_->combobox_disk_cache_size->currentIndex());
  ui_->spinbox_disk_cache_size->setValue(s.value(kSettingsDiskCacheSize, kSettingsDiskCacheSizeDefault).toInt());

  ui_->checkbox_save_playcounts->setChecked(s.value(kSavePlayCounts, kDefaultSavePlayCounts).toBool());
  ui_->checkbox_save_ratings->setChecked(s.value(kSaveRatings, kDefaultSaveRatings).toBool());
  ui_->checkbox_save_lyrics->setChecked(s.value(kSaveLyrics, kDefaultSaveLyrics).toBool());
  ui_->checkbox_overwrite_playcount->setChecked(s.value(kOverwritePlaycount, kDefaultOverwritePlaycount).toBool());
  ui_->checkbox_overwrite_rating->setChecked(s.value(kOverwriteRating, kDefaultOverwriteRating).toBool());

  ui_->checkbox_delete_files->setChecked(s.value(kDeleteFiles, kDefaultDeleteFiles).toBool());

  s.endGroup();

  DiskCacheEnable(ui_->checkbox_disk_cache->checkState());

  UpdateIconDiskCacheSize();

  Init(ui_->layout_collectionsettingspage->parentWidget());
  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void CollectionSettingsPage::Save() {

  Settings s;

  s.beginGroup(kSettingsGroup);

  s.setValue(kStartupScan, ui_->startup_scan->isChecked());
  s.setValue(kMonitor, ui_->monitor->isChecked());
  s.setValue(kSongTracking, ui_->song_tracking->isChecked());
  s.setValue(kMarkSongsUnavailable, ui_->song_tracking->isChecked() ? true : ui_->mark_songs_unavailable->isChecked());
  s.setValue(kSongENUR128LoudnessAnalysis, ui_->song_ebur128_loudness_analysis->isChecked());
  s.setValue(kExpireUnavailableSongs, ui_->expire_unavailable_songs_days->value());

  const QString filter_text = ui_->cover_art_patterns->text();
  s.setValue(kCoverArtPatterns, filter_text.split(u',', Qt::SkipEmptyParts));

  s.setValue(kAutoOpen, ui_->auto_open->isChecked());
  s.setValue(kShowDividers, ui_->show_dividers->isChecked());
  s.setValue(kPrettyCovers, ui_->pretty_covers->isChecked());
  s.setValue(kVariousArtists, ui_->various_artists->isChecked());
  s.setValue(kSkipArticlesForArtists, ui_->checkbox_skip_articles_for_artists->isChecked());
  s.setValue(kSkipArticlesForAlbums, ui_->checkbox_skip_articles_for_albums->isChecked());
  s.setValue(kUseSortTags, ui_->checkbox_use_sort_tags->isChecked());

  s.setValue(kSettingsCacheSize, ui_->spinbox_cache_size->value());
  s.setValue(kSettingsCacheSizeUnit, ui_->combobox_cache_size->currentData().toInt());
  s.setValue(kSettingsDiskCacheEnable, ui_->checkbox_disk_cache->isChecked());
  s.setValue(kSettingsDiskCacheSize, ui_->spinbox_disk_cache_size->value());
  s.setValue(kSettingsDiskCacheSizeUnit, ui_->combobox_disk_cache_size->currentData().toInt());

  s.setValue(kSavePlayCounts, ui_->checkbox_save_playcounts->isChecked());
  s.setValue(kSaveRatings, ui_->checkbox_save_ratings->isChecked());
  s.setValue(kSaveLyrics, ui_->checkbox_save_lyrics->isChecked());
  s.setValue(kOverwritePlaycount, ui_->checkbox_overwrite_playcount->isChecked());
  s.setValue(kOverwriteRating, ui_->checkbox_overwrite_rating->isChecked());

  s.setValue(kDeleteFiles, ui_->checkbox_delete_files->isChecked());

  s.endGroup();

  // The folders of all collections are in the collection database, so a folder moved to another collection keeps its songs.
  QStringList collection_paths;
  for (const CollectionList::Item &item : std::as_const(collections_)) {
    collection_paths << item.paths;
  }
  saved_directory_paths_ = collection_paths;

  for (const CollectionDirectory &dir : collection_directory_model_->directories()) {
    if (!collection_paths.contains(dir.path) && !pending_directory_removals_.contains(dir.path)) {
      pending_directory_removals_.insert(dir.path);
      collection_backend_->RemoveDirectoryAsync(dir);
    }
  }

  for (const QString &path : std::as_const(collection_paths)) {
    if (!collection_directory_model_->paths().contains(path) && !pending_directory_additions_.contains(path) && !pending_directory_removals_.contains(path)) {
      pending_directory_additions_.insert(path);
      collection_backend_->AddDirectoryAsync(path);
    }
  }

  CollectionList::Save(collections_);

  // The collection view shows a collection made from it, otherwise the collection it showed when it still exists.
  int current_id = CollectionList::LoadCurrentId();
  if (new_collection_id_ != -1 && CollectionList::IndexOfId(collections_, new_collection_id_) != -1) {
    current_id = new_collection_id_;
  }
  else if (current_id == CollectionList::kAllCollectionsId ? collections_.count() < 2 : CollectionList::IndexOfId(collections_, current_id) == -1) {
    current_id = collections_.first().id;
  }
  CollectionList::SaveCurrentId(current_id);
  new_collection_id_ = -1;

}

void CollectionSettingsPage::UpdatePendingDirectories() {

  const QStringList database_paths = collection_directory_model_->paths();
  const QSet<QString> additions = pending_directory_additions_;
  for (const QString &path : additions) {
    if (!database_paths.contains(path)) continue;
    pending_directory_additions_.remove(path);

    // A later Apply may have removed this folder while its addition was queued.
    if (!saved_directory_paths_.contains(path) && !pending_directory_removals_.contains(path)) {
      for (const CollectionDirectory &dir : collection_directory_model_->directories()) {
        if (dir.path != path) continue;
        pending_directory_removals_.insert(path);
        collection_backend_->RemoveDirectoryAsync(dir);
        break;
      }
    }
  }

  const QSet<QString> removals = pending_directory_removals_;
  for (const QString &path : removals) {
    if (database_paths.contains(path)) continue;
    pending_directory_removals_.remove(path);

    // Likewise, an explicitly re-added folder must wait for its queued removal to finish.
    if (saved_directory_paths_.contains(path) && !pending_directory_additions_.contains(path)) {
      pending_directory_additions_.insert(path);
      collection_backend_->AddDirectoryAsync(path);
    }
  }

}

void CollectionSettingsPage::AddDirectory() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  QString path = s.value(kLastPath, StandardPaths::WritableLocation(StandardPaths::StandardLocation::MusicLocation)).toString();
  path = QDir::cleanPath(QFileDialog::getExistingDirectory(this, tr("Add directory..."), path));
  if (exiting()) return;

  if (!path.isEmpty()) {
    const QByteArray filesystemtype = QStorageInfo(QFileInfo(path).canonicalFilePath()).fileSystemType();
    if (kRejectedFileSystems.contains(filesystemtype)) {
      QMessageBox messagebox(QMessageBox::Critical, QObject::tr("Invalid collection directory"), QObject::tr("Can't add directory %1 with special filesystem %2 to collection").arg(path, QString::fromUtf8(filesystemtype)));
      (void)messagebox.exec();
      return;
    }
    const QString error = AddDirectoryPath(path);
    if (!error.isEmpty()) {
      QMessageBox messagebox(QMessageBox::Warning, tr("Add folder"), error, QMessageBox::Ok, this);
      (void)messagebox.exec();
      return;
    }

    s.setValue(kLastPath, path);
  }

}

void CollectionSettingsPage::RemoveDirectory() {

  RemoveDirectoryPath(SelectedDirectoryPath());

}

void CollectionSettingsPage::CurrentRowChanged(const QModelIndex &idx) {

  ui_->remove_directory->setEnabled(idx.isValid());
  ui_->move_directory->setEnabled(idx.isValid() && collections_.count() > 1);

}

QString CollectionSettingsPage::SelectedDirectoryPath() const {

  return ui_->list->currentIndex().isValid() ? ui_->list->currentIndex().data().toString() : QString();

}

QString CollectionSettingsPage::CollectionName(const int id) const {

  const int index = CollectionList::IndexOfId(collections_, id);
  return index == -1 ? QString() : collections_[index].name;

}

int CollectionSettingsPage::current_collection_id() const {

  return collection_index_ >= 0 && collection_index_ < collections_.count() ? collections_[collection_index_].id : -1;

}

void CollectionSettingsPage::SetCurrentCollection(const int id) {

  ShowCollection(id);

}

void CollectionSettingsPage::ShowCollection(const int id) {

  collection_index_ = std::max(0, CollectionList::IndexOfId(collections_, id));

  {
    const QSignalBlocker blocker(ui_->combobox_collection);
    ui_->combobox_collection->clear();
    for (const CollectionList::Item &item : std::as_const(collections_)) {
      ui_->combobox_collection->addItem(item.name, item.id);
    }
    ui_->combobox_collection->setCurrentIndex(collection_index_);
  }

  collectionsettings_directory_model_->SetDirectories(collections_.value(collection_index_).paths);
  UpdateCollectionButtons();

}

void CollectionSettingsPage::CollectionIndexChanged(const int index) {

  if (index < 0 || index >= collections_.count()) return;

  collection_index_ = index;
  collectionsettings_directory_model_->SetDirectories(collections_[index].paths);
  UpdateCollectionButtons();

}

void CollectionSettingsPage::UpdateCollectionButtons() {

  const bool directory_selected = ui_->list->currentIndex().isValid();
  ui_->button_remove_collection->setEnabled(collections_.count() > 1);
  ui_->remove_directory->setEnabled(directory_selected);
  ui_->move_directory->setEnabled(directory_selected && collections_.count() > 1);

}

QString CollectionSettingsPage::AddCollection(const QString &name) {

  const QString collection_name = name.trimmed();
  if (collection_name.isEmpty()) {
    return tr("A collection needs a name.");
  }
  if (CollectionList::NameInUse(collections_, collection_name)) {
    return tr("There is already a collection named %1.").arg(collection_name);
  }

  CollectionList::Item item;
  item.id = std::max(next_collection_id_, CollectionList::NextId(collections_));
  item.name = collection_name;
  collections_ << item;
  next_collection_id_ = item.id + 1;

  ShowCollection(item.id);
  set_changed();

  return QString();

}

QString CollectionSettingsPage::RenameCurrentCollection(const QString &name) {

  const int id = current_collection_id();
  if (id == -1) return QString();

  const QString collection_name = name.trimmed();
  if (collection_name.isEmpty()) {
    return tr("A collection needs a name.");
  }
  if (CollectionList::NameInUse(collections_, collection_name, id)) {
    return tr("There is already a collection named %1.").arg(collection_name);
  }

  collections_[collection_index_].name = collection_name;
  ShowCollection(id);
  set_changed();

  return QString();

}

QString CollectionSettingsPage::RemoveCurrentCollection() {

  if (collections_.count() < 2) {
    return tr("The last collection can't be removed.");
  }
  if (current_collection_id() == -1) return QString();

  collections_.removeAt(collection_index_);
  ShowCollection(collections_.value(std::max(0, collection_index_ - 1)).id);
  set_changed();

  return QString();

}

QString CollectionSettingsPage::AddDirectoryPath(const QString &path) {

  if (path.isEmpty() || current_collection_id() == -1) return QString();

  // A folder can only be in the collection database once, songs in a folder inside another folder would be scanned twice.
  int collection_id = -1;
  const QString overlapping_path = CollectionList::OverlappingPath(collections_, path, &collection_id);
  if (!overlapping_path.isEmpty()) {
    const QString collection_name = CollectionName(collection_id);
    if (overlapping_path == path) {
      return tr("The folder %1 is already in the collection %2.").arg(QDir::toNativeSeparators(path), collection_name);
    }
    if (CollectionList::IsPathInFolder(path, overlapping_path)) {
      return tr("The folder %1 is in the folder %2 of the collection %3, a folder can only be in the collection once.").arg(QDir::toNativeSeparators(path), QDir::toNativeSeparators(overlapping_path), collection_name);
    }
    return tr("The folder %1 contains the folder %2 of the collection %3, a folder can only be in the collection once.").arg(QDir::toNativeSeparators(path), QDir::toNativeSeparators(overlapping_path), collection_name);
  }

  collections_[collection_index_].paths << path;
  collectionsettings_directory_model_->AddDirectory(path);
  UpdateCollectionButtons();
  set_changed();

  return QString();

}

void CollectionSettingsPage::RemoveDirectoryPath(const QString &path) {

  if (path.isEmpty()) return;

  for (CollectionList::Item &item : collections_) {
    item.paths.removeAll(path);
  }
  collectionsettings_directory_model_->SetDirectories(collections_.value(collection_index_).paths);
  UpdateCollectionButtons();
  set_changed();

}

void CollectionSettingsPage::MoveDirectoryPath(const QString &path, const int collection_id) {

  const int index = CollectionList::IndexOfId(collections_, collection_id);
  if (path.isEmpty() || index == -1 || collections_[index].paths.contains(path)) return;

  for (CollectionList::Item &item : collections_) {
    item.paths.removeAll(path);
  }
  collections_[index].paths << path;
  collectionsettings_directory_model_->SetDirectories(collections_.value(collection_index_).paths);
  UpdateCollectionButtons();
  set_changed();

}

void CollectionSettingsPage::UpdateMoveDirectoryMenu() {

  menu_move_directory_->clear();
  for (const CollectionList::Item &item : std::as_const(collections_)) {
    if (item.id == current_collection_id()) continue;
    QAction *action = menu_move_directory_->addAction(QString(item.name).replace(u'&', u"&&"_s));
    action->setData(item.id);
  }

}

void CollectionSettingsPage::MoveDirectoryActionTriggered(QAction *action) {

  if (!action) return;

  MoveDirectoryPath(SelectedDirectoryPath(), action->data().toInt());

}

int CollectionSettingsPage::AskForNewCollection() {

  QString name;
  while (true) {
    if (exiting()) return -1;
    bool ok = false;
    name = QInputDialog::getText(this, tr("New collection"), tr("Name of the collection:"), QLineEdit::Normal, name, &ok);
    if (exiting() || !ok) return -1;
    const QString error = AddCollection(name);
    if (error.isEmpty()) break;
    QMessageBox messagebox(QMessageBox::Warning, tr("New collection"), error, QMessageBox::Ok, this);
    (void)messagebox.exec();
  }

  // A collection is made of folders, so its first folder is asked for right away.
  const int id = current_collection_id();
  AddDirectory();

  return id;

}

void CollectionSettingsPage::NewCollection() {

  (void)AskForNewCollection();

}

void CollectionSettingsPage::StartNewCollection() {

  const int id = AskForNewCollection();
  if (id != -1) {
    new_collection_id_ = id;
  }

}

void CollectionSettingsPage::RenameCollection() {

  if (current_collection_id() == -1) return;

  QString name = collections_[collection_index_].name;
  while (!exiting()) {
    bool ok = false;
    name = QInputDialog::getText(this, tr("Rename collection"), tr("Name of the collection:"), QLineEdit::Normal, name, &ok);
    if (exiting() || !ok) return;
    const QString error = RenameCurrentCollection(name);
    if (error.isEmpty()) return;
    QMessageBox messagebox(QMessageBox::Warning, tr("Rename collection"), error, QMessageBox::Ok, this);
    (void)messagebox.exec();
  }

}

void CollectionSettingsPage::RemoveCollection() {

  if (collections_.count() < 2 || current_collection_id() == -1) return;

  const CollectionList::Item item = collections_[collection_index_];
  QMessageBox messagebox(QMessageBox::Question, tr("Remove collection"), tr("Remove the collection %1?").arg(item.name), QMessageBox::Cancel, this);
  if (!item.paths.isEmpty()) {
    messagebox.setInformativeText(tr("Its folders and their songs are removed from the collection when the settings are saved, with their play counts and ratings. The files on disk are kept."));
  }
  QPushButton *button_remove = messagebox.addButton(tr("Remove"), QMessageBox::DestructiveRole);
  messagebox.setDefaultButton(QMessageBox::Cancel);
  (void)messagebox.exec();
  if (exiting() || messagebox.clickedButton() != button_remove) return;

  (void)RemoveCurrentCollection();

}

void CollectionSettingsPage::SongTrackingToggled() {

  ui_->mark_songs_unavailable->setEnabled(!ui_->song_tracking->isChecked());
  if (ui_->song_tracking->isChecked()) {
    ui_->mark_songs_unavailable->setChecked(true);
  }

}

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
void CollectionSettingsPage::DiskCacheEnable(const Qt::CheckState state) {
#else
void CollectionSettingsPage::DiskCacheEnable(const int state) {
#endif

  const bool checked = state == Qt::Checked;
  ui_->label_disk_cache_size->setEnabled(checked);
  ui_->spinbox_disk_cache_size->setEnabled(checked);
  ui_->combobox_disk_cache_size->setEnabled(checked);
  ui_->label_disk_cache_in_use->setEnabled(checked);
  ui_->disk_cache_in_use->setEnabled(checked);
  ui_->button_clear_disk_cache->setEnabled(checked);

}

void CollectionSettingsPage::ClearPixmapDiskCache() {

  collection_model_->ClearIconDiskCache();

  UpdateIconDiskCacheSize();

}

void CollectionSettingsPage::CacheSizeUnitChanged(int index) {

  const CacheSizeUnit cache_size_unit = static_cast<CacheSizeUnit>(ui_->combobox_cache_size->itemData(index).toInt());

  switch (cache_size_unit) {
    case CacheSizeUnit::MB:
      ui_->spinbox_cache_size->setMaximum(std::numeric_limits<int>::max() / 1024);
      break;
    default:
      ui_->spinbox_cache_size->setMaximum(std::numeric_limits<int>::max());
      break;
  }

}

void CollectionSettingsPage::DiskCacheSizeUnitChanged(int index) {

  const CacheSizeUnit cache_size_unit = static_cast<CacheSizeUnit>(ui_->combobox_disk_cache_size->itemData(index).toInt());

  switch (cache_size_unit) {
    case CacheSizeUnit::GB:
      ui_->spinbox_disk_cache_size->setMaximum(4);
      break;
    default:
      ui_->spinbox_disk_cache_size->setMaximum(std::numeric_limits<int>::max());
      break;
  }

}

void CollectionSettingsPage::UpdateIconDiskCacheSize() {

  ui_->disk_cache_in_use->setText(collection_model_->icon_disk_cache_size() == 0 ? u"empty"_s : Utilities::PrettySize(collection_model_->icon_disk_cache_size()));

}

void CollectionSettingsPage::WriteAllSongsStatisticsToFiles() {

  QMessageBox confirmation_dialog(QMessageBox::Question, tr("Write all playcounts and ratings to files"), tr("Are you sure you want to write song playcounts and ratings to file for all songs in your collection?"), QMessageBox::Yes | QMessageBox::Cancel);
  if (confirmation_dialog.exec() != QMessageBox::Yes || exiting()) {
    return;
  }

  collection_->SyncPlaycountAndRatingToFilesAsync();

}
