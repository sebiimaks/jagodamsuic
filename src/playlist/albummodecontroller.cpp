/*
 * Jagoda Music Player
 * Copyright 2026, jagodamsuic contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "albummodecontroller.h"

#include <utility>

#include <QItemSelectionModel>
#include <QScopedValueRollback>

#include "collection/collectionbackend.h"
#include "collection/collectionfilter.h"
#include "collection/collectionitem.h"
#include "collection/collectionmodel.h"
#include "collection/collectiontreeview.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/albumcoverloaderoptions.h"
#include "covermanager/albumcoverloaderresult.h"
#include "playlist.h"
#include "playlistmanager.h"
#include "playlistview.h"

using namespace Qt::Literals::StringLiterals;

AlbumModeController::AlbumModeController(CollectionModel *collection_model,
                                         CollectionTreeView *collection_view,
                                         PlaylistContainer *container,
                                         SharedPtr<PlaylistManager> manager,
                                         SharedPtr<AlbumCoverLoader> cover_loader,
                                         QObject *parent)
    : QObject(parent),
      collection_model_(collection_model),
      collection_view_(collection_view),
      container_(container),
      manager_(std::move(manager)),
      cover_loader_(std::move(cover_loader)) {

  refresh_timer_.setSingleShot(true);
  refresh_timer_.setInterval(30);
  QObject::connect(&refresh_timer_, &QTimer::timeout, this, &AlbumModeController::Refresh);
  QObject::connect(collection_model, &CollectionModel::CoverTypesChanged, this, [this]() {
    if (!AlbumMode()) return;
    // A new priority order can select a different image from the same track.
    UpdateCover(SongList());
    ScheduleRefresh();
  });
  QObject::connect(container, &PlaylistContainer::ViewModeChanged, this, &AlbumModeController::ModeChanged);
  QObject::connect(collection_view->selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex &current) {
    // Restoring collection focus after a reload is not navigation away from a playing album snapshot.
    if (!follow_selection_ && (!current.isValid() || collection_view_->is_restoring_focus())) return;
    follow_selection_ = true;
    ScheduleRefresh();
  });
  QObject::connect(collection_view, &QTreeView::clicked, this, [this]() {
    follow_selection_ = true;
    ScheduleRefresh();
  });
  QObject::connect(collection_view, &QTreeView::doubleClicked, this, &AlbumModeController::Activate);
  QObject::connect(&*manager_, &PlaylistManager::CurrentChanged, this, [this](Playlist *playlist, int) {
    CurrentPlaylistChanged(playlist);
  });

  QObject::connect(collection_model, &QAbstractItemModel::modelAboutToBeReset, this, [this]() {
    if (!AlbumMode() || !follow_selection_) return;
    CancelCover();
    has_cover_song_ = false;
    container_->view()->SetAlbumBackground(QImage());
    QScopedValueRollback<bool> refreshing(refreshing_, true);
    manager_->ShowAlbum(SongList(), tr("Select an album"));
  });
  QObject::connect(&*collection_model->backend(), &CollectionBackend::AlbumArtChanged, this, [this](const SongList &songs) {
    if (!AlbumMode() || !has_cover_song_) return;
    // A replacement can keep the same image URL or embedded flag and mtime.
    // Invalidate even an in-flight load before waiting for the model to update.
    for (const Song &song : songs) {
      if (song.id() != cover_song_.id() || song.directory_id() != cover_song_.directory_id() || song != cover_song_) continue;
      UpdateCover(SongList());
      ScheduleRefresh();
      break;
    }
  });
  // Reloading and scanning populate the source in batches; a preview must converge to the complete album.
  for (QAbstractItemModel *model : {static_cast<QAbstractItemModel*>(collection_model), static_cast<QAbstractItemModel*>(collection_model->filter())}) {
    QObject::connect(model, &QAbstractItemModel::modelReset, this, &AlbumModeController::ScheduleRefresh);
    QObject::connect(model, &QAbstractItemModel::rowsInserted, this, &AlbumModeController::ScheduleRefresh);
    QObject::connect(model, &QAbstractItemModel::rowsRemoved, this, &AlbumModeController::ScheduleRefresh);
    QObject::connect(model, &QAbstractItemModel::layoutChanged, this, &AlbumModeController::ScheduleRefresh);
    QObject::connect(model, &QAbstractItemModel::dataChanged, this, &AlbumModeController::ScheduleRefresh);
  }
  if (cover_loader_) {
    QObject::connect(&*cover_loader_, &AlbumCoverLoader::AlbumCoverLoaded, this, &AlbumModeController::CoverLoaded);
  }
  ModeChanged(container->view_mode());

}

AlbumModeController::~AlbumModeController() {
  CancelCover();
  if (album_mode_ && collection_view_) collection_view_->SetAddOnDoubleClick(original_add_on_double_click_);
}

bool AlbumModeController::AlbumMode() const {
  return container_ && container_->view_mode() == PlaylistContainer::ViewMode::Album;
}

void AlbumModeController::ModeChanged(const PlaylistContainer::ViewMode mode) {

  const bool album = mode == PlaylistContainer::ViewMode::Album;
  if (album_mode_ == album) return;
  album_mode_ = album;
  if (album) {
    original_add_on_double_click_ = collection_view_->add_on_double_click();
    collection_view_->SetAddOnDoubleClick(false);
    container_->view()->SetAlbumBackground(QImage());
    if (manager_->IsAlbumPlaylist(manager_->current_id())) {
      // "Go to playing playlist" may return to an album snapshot while another album is selected on the left.
      follow_selection_ = false;
      UpdateCover(manager_->current()->GetAllSongs());
    }
    else {
      follow_selection_ = true;
      Refresh();
    }
  }
  else {
    refresh_timer_.stop();
    CancelCover();
    has_cover_song_ = false;
    collection_view_->SetAddOnDoubleClick(original_add_on_double_click_);
    container_->view()->ClearAlbumBackground();
  }

}

void AlbumModeController::CollectionChanged() {
  follow_selection_ = true;
  ScheduleRefresh();
}

void AlbumModeController::ScheduleRefresh() {
  // Coalesce model updates without postponing the refresh indefinitely while collection batches keep arriving.
  if (AlbumMode() && !refresh_timer_.isActive()) refresh_timer_.start();
}

void AlbumModeController::Refresh() {

  if (!AlbumMode() || !collection_model_ || !collection_view_ || refreshing_) return;
  refresh_timer_.stop();
  if (!follow_selection_) {
    if (manager_->IsAlbumPlaylist(manager_->current_id())) UpdateCover(manager_->current()->GetAllSongs());
    return;
  }
  QScopedValueRollback<bool> refreshing(refreshing_, true);
  const QModelIndex source_index = collection_model_->filter()->mapToSource(collection_view_->currentIndex());
  const SongList songs = collection_model_->AlbumSongs(source_index);
  const QString title = songs.isEmpty() ? tr("Select an album") : CollectionModel::TextOrUnknown(songs.first().album());
  manager_->ShowAlbum(songs, title);
  UpdateCover(songs);

}

void AlbumModeController::CurrentPlaylistChanged(Playlist *playlist) {

  if (refreshing_ || !AlbumMode() || !playlist || !manager_->IsAlbumPlaylist(playlist->id())) return;
  follow_selection_ = false;
  UpdateCover(playlist->GetAllSongs());

}

void AlbumModeController::Activate(const QModelIndex &index) {

  if (!AlbumMode() || !index.isValid()) return;
  const QModelIndex source_index = collection_model_->filter()->mapToSource(index);
  if (!source_index.isValid()) return;
  const CollectionItem *item = collection_model_->IndexToItem(source_index);
  const Song requested_song = item->type == CollectionItem::Type::Song ? item->metadata : Song();
  follow_selection_ = true;
  Refresh();
  Playlist *playlist = manager_->current();
  if (!manager_->IsAlbumPlaylist(playlist->id()) || playlist->rowCount() == 0) return;
  int row = 0;
  if (requested_song.is_valid()) {
    const SongList songs = playlist->GetAllSongs();
    row = -1;
    for (int i = 0; i < songs.count(); ++i) {
      if (songs[i].id() == requested_song.id() && songs[i].url() == requested_song.url() && songs[i].beginning_nanosec() == requested_song.beginning_nanosec()) {
        row = i;
        break;
      }
    }
    if (row < 0) return;
  }
  Q_EMIT PlayRequested(playlist->index(row, 0));

}

void AlbumModeController::CancelCover() {
  const quint64 old_id = std::exchange(cover_request_id_, 0);
  if (old_id && cover_loader_) cover_loader_->CancelTask(old_id);
}

void AlbumModeController::UpdateCover(const SongList &songs) {

  if (songs.isEmpty() || !collection_model_) {
    CancelCover();
    has_cover_song_ = false;
    container_->view()->SetAlbumBackground(QImage());
    return;
  }
  const auto &types = collection_model_->cover_types();
  Song song = songs.first();
  for (const Song &candidate : songs) {
    if (AlbumCoverLoaderOptions::HasCoverReference(candidate, types)) {
      song = candidate;
      break;
    }
  }
  if (has_cover_song_ && cover_song_.id() == song.id() && cover_song_.directory_id() == song.directory_id() && cover_song_ == song &&
      cover_song_.mtime() == song.mtime() && cover_song_.IsArtEqual(song)) return;
  CancelCover();
  cover_song_ = song;
  has_cover_song_ = true;
  container_->view()->SetAlbumBackground(QImage());
  if (!cover_loader_) return;
  AlbumCoverLoaderOptions options(AlbumCoverLoaderOptions::Option::OriginalImage);
  options.types = types;
  options.default_cover.clear();
  cover_request_id_ = cover_loader_->LoadImageAsync(options, song);

}

void AlbumModeController::CoverLoaded(const quint64 id, const AlbumCoverLoaderResult &result) {

  if (!AlbumMode() || id == 0 || id != cover_request_id_) return;
  cover_request_id_ = 0;
  if (!result.success || result.type == AlbumCoverLoaderResult::Type::None || result.type == AlbumCoverLoaderResult::Type::Unset) {
    container_->view()->SetAlbumBackground(QImage());
    return;
  }
  container_->view()->SetAlbumBackground(result.album_cover.image);

}
