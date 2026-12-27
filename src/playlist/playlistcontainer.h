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

#ifndef PLAYLISTCONTAINER_H
#define PLAYLISTCONTAINER_H

#include "config.h"

#include <QObject>
#include <QWidget>
#include <QString>
#include <QIcon>

class QTimer;
class QLabel;
class QMenu;
class QAction;
class QEvent;
class QKeyEvent;
class QResizeEvent;

class Playlist;
class PlaylistManager;
class PlaylistView;

class Ui_PlaylistContainer;

#include "includes/shared_ptr.h"

class PlaylistContainer : public QWidget {
  Q_OBJECT

 public:
  explicit PlaylistContainer(QWidget *parent = nullptr);
  ~PlaylistContainer() override;

  enum class ViewMode { Playlists, Album };
  Q_ENUM(ViewMode)

  void SetViewMode(ViewMode mode);
  ViewMode view_mode() const { return view_mode_; }

  struct Actions {
    QAction *new_playlist = nullptr;
    QAction *load_playlist = nullptr;
    QAction *save_playlist = nullptr;
    QAction *clear_playlist = nullptr;
    QAction *next_playlist = nullptr;
    QAction *previous_playlist = nullptr;
    QAction *last_playlist = nullptr;
    QAction *active_playlist = nullptr;
    QAction *close_playlist = nullptr;
    QAction *save_all_playlists = nullptr;
    QAction *shuffle_playlist = nullptr;
    QAction *remove_duplicates = nullptr;
    QAction *remove_unavailable = nullptr;
  };

  void SetActions(const Actions &actions);
  // Adds a widget to the header, between the playlist tabs and the filter field, like the summary of the playlist.
  void AddHeaderWidget(QWidget *widget);
  void SetManager(SharedPtr<PlaylistManager> manager);
  void ReloadSettings();

  bool SearchFieldHasFocus() const;
  void FocusSearchField();

  PlaylistView *view() const;

  bool eventFilter(QObject *objectWatched, QEvent *event) override;

 Q_SIGNALS:
  void UndoRedoActionsChanged(QAction *undo, QAction *redo);
  void ViewSelectionModelChanged();
  void LastTabCloseRequested();
  void ViewModeChanged(PlaylistContainer::ViewMode mode);

 protected:
  // QWidget
  void resizeEvent(QResizeEvent *e) override;

 private Q_SLOTS:
  void NewPlaylist();
  void LoadPlaylist();
  void SaveCurrentPlaylist() { SavePlaylist(-1); }
  void SavePlaylist(const int id);
  void ClearPlaylist();
  void CloseCurrentPlaylist();
  void GoToNextPlaylistTab();
  void GoToPreviousPlaylistTab();
  void GoToLastPlaylistTab();
  void GoToActivePlaylistTab();

  void SetViewModel(Playlist *playlist, const int scroll_position);
  void PlaylistAdded(const int id, const QString &name, bool favorite);
  void PlaylistClosed(const int id);
  void PlaylistRenamed(const int id, const QString &new_name);

  void Started();

  void Save();

  void UpdateMenu();

  void SelectionChanged();
  void MaybeUpdateFilter();
  void UpdateFilter();
  void FocusOnFilter(QKeyEvent *event);

  void UpdateNoMatchesLabel();

 public Q_SLOTS:
  void ActivePlaying();
  void ActivePaused();
  void ActiveStopped();

 private:
  void UpdateActiveIcon(const QIcon &icon);
  void RepositionNoMatchesLabel(bool force = false);
  void UpdateModeControls();
  void SaveViewMode();
  void RestoreViewMode();

 private:
  Ui_PlaylistContainer *ui_;

  SharedPtr<PlaylistManager> manager_;
  QAction *undo_;
  QAction *redo_;
  Playlist *playlist_;

  bool starting_up_;
  bool manager_initialized_;
  bool restore_mode_pending_;
  ViewMode view_mode_;
  ViewMode saved_view_mode_;
  QAction *playlists_mode_action_;
  QAction *album_mode_action_;

  Actions actions_;
  QMenu *menu_;
  bool show_clear_;

  QLabel *no_matches_label_;

  QTimer *filter_timer_;
};

#endif  // PLAYLISTCONTAINER_H
