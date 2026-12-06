/*
 * Jagoda Music Player
 * Copyright 2026, jagodamsuic contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef ALBUMMODECONTROLLER_H
#define ALBUMMODECONTROLLER_H

#include <QObject>
#include <QModelIndex>
#include <QPointer>
#include <QTimer>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "playlistcontainer.h"

class AlbumCoverLoader;
class AlbumCoverLoaderResult;
class CollectionModel;
class CollectionTreeView;
class Playlist;
class PlaylistManager;

// Browsing changes the displayed album; only explicit activation requests playback.
class AlbumModeController : public QObject {
  Q_OBJECT

 public:
  AlbumModeController(CollectionModel *collection_model,
                      CollectionTreeView *collection_view,
                      PlaylistContainer *container,
                      SharedPtr<PlaylistManager> manager,
                      SharedPtr<AlbumCoverLoader> cover_loader,
                      QObject *parent = nullptr);
  ~AlbumModeController() override;

 public Q_SLOTS:
  void CollectionChanged();

 Q_SIGNALS:
  void PlayRequested(const QModelIndex &index);

 private:
  void ModeChanged(PlaylistContainer::ViewMode mode);
  void ScheduleRefresh();
  void Refresh();
  void Activate(const QModelIndex &index);
  void CurrentPlaylistChanged(Playlist *playlist);
  void UpdateCover(const SongList &songs);
  void CancelCover();
  void CoverLoaded(quint64 id, const AlbumCoverLoaderResult &result);
  bool AlbumMode() const;

  friend class AlbumModeControllerTest;

  QPointer<CollectionModel> collection_model_;
  QPointer<CollectionTreeView> collection_view_;
  QPointer<PlaylistContainer> container_;
  SharedPtr<PlaylistManager> manager_;
  SharedPtr<AlbumCoverLoader> cover_loader_;
  QTimer refresh_timer_;
  bool album_mode_ = false;
  bool original_add_on_double_click_ = true;
  bool refreshing_ = false;
  bool follow_selection_ = true;
  quint64 cover_request_id_ = 0;
  bool has_cover_song_ = false;
  Song cover_song_;
};

#endif  // ALBUMMODECONTROLLER_H
