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

#include <QApplication>
#include <QObject>
#include <QWidget>
#include <QItemSelectionModel>
#include <QSortFilterProxyModel>
#include <QScrollBar>
#include <QAction>
#include <QList>
#include <QPoint>
#include <QString>
#include <QSize>
#include <QFont>
#include <QIcon>
#include <QColor>
#include <QFrame>
#include <QPalette>
#include <QTimer>
#include <QMenu>
#include <QFileDialog>
#include <QLabel>
#include <QKeySequence>
#include <QToolButton>
#include <QActionGroup>
#include <QSignalBlocker>
#include <QUndoStack>
#include <QtEvents>
#include <QSettings>

#include "includes/shared_ptr.h"
#include "core/iconloader.h"
#include "core/symboliciconengine.h"
#include "core/settings.h"
#include "filterparser/filterparser.h"
#include "playlist.h"
#include "playlisttabbar.h"
#include "playlistview.h"
#include "playlistcontainer.h"
#include "playlistmanager.h"
#include "playlistfilter.h"
#include "playlistparsers/playlistparser.h"
#include "ui_playlistcontainer.h"
#include "widgets/searchfield.h"
#include "widgets/headerdropdown.h"
#include "constants/appearancesettings.h"
#include "constants/playlistsettings.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kSettingsGroup[] = "Playlist";
constexpr char kCurrentPlaylist[] = "current_playlist";
constexpr char kViewMode[] = "view_mode";
constexpr char kLastLoadPlaylist[] = "last_load_playlist";
constexpr int kFilterDelayMs = 100;
constexpr int kFilterDelayPlaylistSizeThreshold = 5000;
}  // namespace

PlaylistContainer::PlaylistContainer(QWidget *parent)
    : QWidget(parent),
      ui_(new Ui_PlaylistContainer),
      manager_(nullptr),
      undo_(nullptr),
      redo_(nullptr),
      playlist_(nullptr),
      starting_up_(true),
      manager_initialized_(false),
      restore_mode_pending_(true),
      view_mode_(ViewMode::Playlists),
      saved_view_mode_(ViewMode::Playlists),
      playlists_mode_action_(nullptr),
      album_mode_action_(nullptr),
      menu_(new QMenu(this)),
      show_clear_(true),
      no_matches_label_(nullptr),
      filter_timer_(new QTimer(this)) {

  ui_->setupUi(this);

  Settings settings;
  settings.beginGroup(kSettingsGroup);
  if (settings.value(kViewMode, static_cast<int>(ViewMode::Playlists)).toInt() == static_cast<int>(ViewMode::Album)) {
    saved_view_mode_ = ViewMode::Album;
  }
  settings.endGroup();

  QMenu *mode_menu = new QMenu(ui_->view_mode_button);
  QActionGroup *mode_actions = new QActionGroup(mode_menu);
  mode_actions->setExclusive(true);
  playlists_mode_action_ = mode_menu->addAction(tr("Playlist Mode"));
  album_mode_action_ = mode_menu->addAction(tr("Album Mode"));
  for (QAction *action : { playlists_mode_action_, album_mode_action_ }) {
    action->setCheckable(true);
    mode_actions->addAction(action);
  }
  QObject::connect(playlists_mode_action_, &QAction::triggered, this, [this]() { SetViewMode(ViewMode::Playlists); });
  QObject::connect(album_mode_action_, &QAction::triggered, this, [this]() { SetViewMode(ViewMode::Album); });
  ui_->view_mode_button->setMenu(mode_menu);
  ui_->view_mode_button->SetWidthLabels({ tr("Playlist Mode"), tr("Album Mode") });
  ui_->view_mode_button->setToolTip(tr("Choose the view to show"));
  UpdateModeControls();

  no_matches_label_ = new QLabel(ui_->playlist);
  no_matches_label_->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
  no_matches_label_->setAttribute(Qt::WA_TransparentForMouseEvents);
  no_matches_label_->setWordWrap(true);
  no_matches_label_->raise();
  no_matches_label_->hide();

  // Set the colour of the no matches label to the disabled text colour
  QPalette no_matches_palette = no_matches_label_->palette();
  const QColor no_matches_color = no_matches_palette.color(QPalette::Disabled, QPalette::Text);
  no_matches_palette.setColor(QPalette::Normal, QPalette::WindowText, no_matches_color);
  no_matches_palette.setColor(QPalette::Inactive, QPalette::WindowText, no_matches_color);
  no_matches_label_->setPalette(no_matches_palette);

  // Make it bold
  QFont no_matches_font = no_matches_label_->font();
  no_matches_font.setBold(true);
  no_matches_label_->setFont(no_matches_font);

  // The tab bar remains alive while Album mode shows a temporary playlist.
  ui_->tab_bar->setExpanding(false);
  ui_->tab_bar->setMovable(true);
  ui_->tab_bar->setDrawBase(false);

  // The other playlist actions are in the menu at the end of the header.
  ui_->menu_button->setIcon(IconLoader::Load(u"symbolic-more"_s));
  ui_->menu_button->setToolTip(tr("Playlist actions"));
  ui_->menu_button->setAccessibleName(tr("Playlist actions"));
  ui_->menu_button->setMenu(menu_);
  QObject::connect(menu_, &QMenu::aboutToShow, this, &PlaylistContainer::UpdateMenu);

  // Connections
  QObject::connect(ui_->tab_bar, &PlaylistTabBar::currentChanged, this, &PlaylistContainer::Save);
  QObject::connect(ui_->tab_bar, &PlaylistTabBar::Save, this, &PlaylistContainer::SavePlaylist);

  // set up timer for delayed filter updates
  filter_timer_->setSingleShot(true);
  filter_timer_->setInterval(kFilterDelayMs);
  QObject::connect(filter_timer_, &QTimer::timeout, this, &PlaylistContainer::UpdateFilter);

  // Replace playlist search filter with native search box.
  QObject::connect(ui_->search_field, &SearchField::textChanged, this, &PlaylistContainer::MaybeUpdateFilter);
  QObject::connect(ui_->playlist, &PlaylistView::FocusOnFilterSignal, this, &PlaylistContainer::FocusOnFilter);
  ui_->search_field->installEventFilter(this);

  ui_->search_field->setToolTip(FilterParser::ToolTip());
  ui_->search_field->setPlaceholderText(tr("Filter playlist"));

  ReloadSettings();

}

PlaylistContainer::~PlaylistContainer() { delete ui_; }

PlaylistView *PlaylistContainer::view() const { return ui_->playlist; }

void PlaylistContainer::SetViewMode(const ViewMode mode) {

  restore_mode_pending_ = false;
  if (view_mode_ == mode) {
    SaveViewMode();
    return;
  }

  view_mode_ = mode;
  UpdateModeControls();
  SaveViewMode();
  // Change the UI before the synchronous CurrentChanged signal, so it cannot enter this transition again.
  if (mode == ViewMode::Playlists && manager_) manager_->ShowPlaylists();
  Q_EMIT ViewModeChanged(mode);

}

void PlaylistContainer::UpdateModeControls() {

  const bool album = view_mode_ == ViewMode::Album;
  playlists_mode_action_->setChecked(!album);
  album_mode_action_->setChecked(album);
  ui_->view_mode_button->SetLabel(album ? tr("Album Mode") : tr("Playlist Mode"));
  ui_->view_mode_button->setAccessibleName(tr("View: %1").arg(album ? tr("Album Mode") : tr("Playlist Mode")));
  ui_->tab_bar->setVisible(!album);
  ui_->create_new->setVisible(!album);
  ui_->menu_button->setVisible(!album);
  ui_->album_title->setVisible(album);
  const QString title = manager_ && manager_->IsAlbumPlaylist(manager_->current_id()) ? manager_->playlist_name(manager_->current_id()) : QString();
  ui_->album_title->setText(title.isEmpty() ? tr("Select an album") : title);
  ui_->album_title->setToolTip(title);
  ui_->search_field->setPlaceholderText(album ? tr("Filter album") : tr("Filter playlist"));

}

void PlaylistContainer::SaveViewMode() {

  if (restore_mode_pending_) return;
  Settings settings;
  settings.beginGroup(kSettingsGroup);
  settings.setValue(kViewMode, static_cast<int>(view_mode_));

}

void PlaylistContainer::RestoreViewMode() {

  if (!restore_mode_pending_ || !manager_initialized_ || !playlist_) return;
  // MainWindow finishes connecting its album controller after the playlist manager is initialized.
  QTimer::singleShot(0, this, [this]() {
    if (!restore_mode_pending_) return;
    SetViewMode(saved_view_mode_);
  });

}

void PlaylistContainer::SetActions(const Actions &actions) {

  actions_ = actions;

  ui_->create_new->setDefaultAction(actions.new_playlist);

  ui_->tab_bar->SetActions(actions.new_playlist, actions.load_playlist);

  QObject::connect(actions.new_playlist, &QAction::triggered, this, &PlaylistContainer::NewPlaylist);
  QObject::connect(actions.load_playlist, &QAction::triggered, this, &PlaylistContainer::LoadPlaylist);
  QObject::connect(actions.save_playlist, &QAction::triggered, this, &PlaylistContainer::SaveCurrentPlaylist);
  QObject::connect(actions.clear_playlist, &QAction::triggered, this, &PlaylistContainer::ClearPlaylist);
  QObject::connect(actions.next_playlist, &QAction::triggered, this, &PlaylistContainer::GoToNextPlaylistTab);
  QObject::connect(actions.previous_playlist, &QAction::triggered, this, &PlaylistContainer::GoToPreviousPlaylistTab);
  QObject::connect(actions.last_playlist, &QAction::triggered, this, &PlaylistContainer::GoToLastPlaylistTab);
  QObject::connect(actions.active_playlist, &QAction::triggered, this, &PlaylistContainer::GoToActivePlaylistTab);
  QObject::connect(actions.close_playlist, &QAction::triggered, this, &PlaylistContainer::CloseCurrentPlaylist);
  QObject::connect(&*ui_->tab_bar, &PlaylistTabBar::LastTabCloseRequested, this, &PlaylistContainer::LastTabCloseRequested);
  if (manager_) {
    QObject::connect(actions.save_all_playlists, &QAction::triggered, &*manager_, &PlaylistManager::SaveAllPlaylists);
  }

}

void PlaylistContainer::SetManager(SharedPtr<PlaylistManager> manager) {

  manager_ = manager;
  ui_->tab_bar->SetManager(manager);

  QObject::connect(ui_->tab_bar, &PlaylistTabBar::CurrentIdChanged, &*manager, &PlaylistManager::SetCurrentPlaylist);
  QObject::connect(ui_->tab_bar, &PlaylistTabBar::Rename, &*manager, &PlaylistManager::Rename);
  QObject::connect(ui_->tab_bar, &PlaylistTabBar::Close, &*manager, &PlaylistManager::Close);
  QObject::connect(ui_->tab_bar, &PlaylistTabBar::PlaylistFavorited, &*manager, &PlaylistManager::Favorite);

  QObject::connect(ui_->tab_bar, &PlaylistTabBar::PlaylistOrderChanged, &*manager, &PlaylistManager::ChangePlaylistOrder);

  QObject::connect(&*manager, &PlaylistManager::CurrentChanged, this, &PlaylistContainer::SetViewModel);
  QObject::connect(&*manager, &PlaylistManager::PlaylistAdded, this, &PlaylistContainer::PlaylistAdded);
  QObject::connect(&*manager, &PlaylistManager::PlaylistManagerInitialized, this, &PlaylistContainer::Started);
  QObject::connect(&*manager, &PlaylistManager::PlaylistClosed, this, &PlaylistContainer::PlaylistClosed);
  QObject::connect(&*manager, &PlaylistManager::PlaylistRenamed, this, &PlaylistContainer::PlaylistRenamed);

}

void PlaylistContainer::SetViewModel(Playlist *playlist, const int scroll_position) {

  const bool pending_filter = filter_timer_->isActive();
  filter_timer_->stop();

  if (view()->selectionModel()) {
    QObject::disconnect(view()->selectionModel(), &QItemSelectionModel::selectionChanged, this, &PlaylistContainer::SelectionChanged);
  }
  if (playlist_ && playlist_->filter()) {
    QObject::disconnect(playlist_->filter(), &QSortFilterProxyModel::modelReset, this, &PlaylistContainer::UpdateNoMatchesLabel);
    QObject::disconnect(playlist_->filter(), &QSortFilterProxyModel::rowsInserted, this, &PlaylistContainer::UpdateNoMatchesLabel);
    QObject::disconnect(playlist_->filter(), &QSortFilterProxyModel::rowsRemoved, this, &PlaylistContainer::UpdateNoMatchesLabel);
  }
  if (playlist_) {
    QObject::disconnect(playlist_, &Playlist::modelReset, this, &PlaylistContainer::UpdateNoMatchesLabel);
    QObject::disconnect(playlist_, &Playlist::rowsInserted, this, &PlaylistContainer::UpdateNoMatchesLabel);
    QObject::disconnect(playlist_, &Playlist::rowsRemoved, this, &PlaylistContainer::UpdateNoMatchesLabel);
  }

  // A mode change can arrive before the delayed filter update of a large playlist.
  if (pending_filter && playlist_ && playlist_ != playlist) {
    playlist_->filter()->SetFilterString(ui_->search_field->text());
  }

  playlist_ = playlist;

  // Set the view
  playlist->IgnoreSorting(true);
  view()->setModel(playlist->filter());
  view()->SetPlaylist(playlist);
  const bool album = manager_->IsAlbumPlaylist(manager_->current_id());
  view()->SetStructuralEditingEnabled(!album);
  view()->selectionModel()->select(manager_->current_selection(), QItemSelectionModel::ClearAndSelect);
  view()->verticalScrollBar()->setValue(scroll_position);
  playlist->IgnoreSorting(false);

  QObject::connect(view()->selectionModel(), &QItemSelectionModel::selectionChanged, this, &PlaylistContainer::SelectionChanged);
  Q_EMIT ViewSelectionModelChanged();

  // Update filter
  {
    // Restoring the text must not apply a filter again or jump to the playing track.
    const QSignalBlocker blocker(ui_->search_field);
    ui_->search_field->setText(playlist->filter()->filter_string());
  }

  // Update the no matches label
  QObject::connect(playlist_->filter(), &QSortFilterProxyModel::modelReset, this, &PlaylistContainer::UpdateNoMatchesLabel);
  QObject::connect(playlist_->filter(), &QSortFilterProxyModel::rowsInserted, this, &PlaylistContainer::UpdateNoMatchesLabel);
  QObject::connect(playlist_->filter(), &QSortFilterProxyModel::rowsRemoved, this, &PlaylistContainer::UpdateNoMatchesLabel);
  QObject::connect(playlist_, &Playlist::modelReset, this, &PlaylistContainer::UpdateNoMatchesLabel);
  QObject::connect(playlist_, &Playlist::rowsInserted, this, &PlaylistContainer::UpdateNoMatchesLabel);
  QObject::connect(playlist_, &Playlist::rowsRemoved, this, &PlaylistContainer::UpdateNoMatchesLabel);
  UpdateNoMatchesLabel();

  // Ensure that tab is current
  if (!album && ui_->tab_bar->current_id() != manager_->current_id()) {
    ui_->tab_bar->set_current_id(manager_->current_id());
  }

  // Sort out the undo/redo actions
  delete undo_;
  delete redo_;
  // Disconnected actions cannot become enabled again when metadata updates touch the preview's undo stack.
  undo_ = album ? new QAction(tr("Undo"), this) : playlist->undo_stack()->createUndoAction(this, tr("Undo"));
  redo_ = album ? new QAction(tr("Redo"), this) : playlist->undo_stack()->createRedoAction(this, tr("Redo"));
  if (album) {
    undo_->setEnabled(false);
    redo_->setEnabled(false);
  }
  undo_->setIcon(IconLoader::Load(u"edit-undo"_s));
  undo_->setShortcut(QKeySequence::Undo);
  redo_->setIcon(IconLoader::Load(u"edit-redo"_s));
  redo_->setShortcut(QKeySequence::Redo);

  // The actions are in the menu of the header, they're added here too so their shortcuts work while the menu is closed.
  addAction(undo_);
  addAction(redo_);

  Q_EMIT UndoRedoActionsChanged(undo_, redo_);

  const ViewMode mode = album ? ViewMode::Album : ViewMode::Playlists;
  const bool mode_changed = view_mode_ != mode;
  view_mode_ = mode;
  UpdateModeControls();
  SaveViewMode();
  RestoreViewMode();
  if (mode_changed) Q_EMIT ViewModeChanged(mode);

}

void PlaylistContainer::ReloadSettings() {

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  int iconsize = s.value(AppearanceSettings::kIconSizePlaylistButtons, AppearanceSettings::kDefaultIconSizePlaylistButtons).toInt();
  s.endGroup();

  ui_->create_new->setIconSize(QSize(iconsize, iconsize));
  ui_->menu_button->setIconSize(QSize(iconsize, iconsize));
  ui_->search_field->setIconSize(iconsize);

  s.beginGroup(PlaylistSettings::kSettingsGroup);
  const bool playlist_clear = s.value(PlaylistSettings::kPlaylistClear, PlaylistSettings::kDefaultPlaylistClear).toBool();
  const bool show_toolbar = s.value(PlaylistSettings::kShowToolbar, PlaylistSettings::kDefaultShowToolbar).toBool();
  s.endGroup();

  show_clear_ = playlist_clear;

  ui_->toolbar->setVisible(show_toolbar);

  if (!show_toolbar) ui_->search_field->clear();

}

bool PlaylistContainer::SearchFieldHasFocus() const {
  return ui_->toolbar->isVisible() && ui_->search_field->hasFocus();
}

void PlaylistContainer::FocusSearchField() {
  if (ui_->toolbar->isVisible()) ui_->search_field->setFocus();
}

void PlaylistContainer::ActivePlaying() {
  UpdateActiveIcon(SymbolicIconEngine::Icon(u"symbolic-playing"_s, SymbolicIconEngine::Style::Accent));
}

void PlaylistContainer::ActivePaused() {
  UpdateActiveIcon(SymbolicIconEngine::Icon(u"symbolic-pause"_s, SymbolicIconEngine::Style::Accent));
}

void PlaylistContainer::ActiveStopped() { UpdateActiveIcon(QIcon()); }

void PlaylistContainer::UpdateActiveIcon(const QIcon &icon) {

  ui_->tab_bar->SetActiveIcon(manager_->active_id(), icon);

}

void PlaylistContainer::PlaylistAdded(const int id, const QString &name, const bool favorite) {

  const int index = ui_->tab_bar->count();
  ui_->tab_bar->InsertTab(id, index, name, favorite);

  // Are we start up, should we select this tab?
  Settings s;
  s.beginGroup(kSettingsGroup);
  const int current_playlist = s.value(kCurrentPlaylist, 1).toInt();
  s.endGroup();

  if (starting_up_ && current_playlist == id) {
    starting_up_ = false;
    ui_->tab_bar->set_current_id(id);
  }

}

void PlaylistContainer::Started() {
  starting_up_ = false;
  manager_initialized_ = true;
  RestoreViewMode();
}

void PlaylistContainer::PlaylistClosed(const int id) {

  ui_->tab_bar->RemoveTab(id);

}

void PlaylistContainer::PlaylistRenamed(const int id, const QString &new_name) {
  ui_->tab_bar->set_text_by_id(id, new_name);
}

void PlaylistContainer::NewPlaylist() {
  SetViewMode(ViewMode::Playlists);
  manager_->New(tr("Playlist"));
}

void PlaylistContainer::LoadPlaylist() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  QString filename = s.value(kLastLoadPlaylist).toString();
  filename = QFileDialog::getOpenFileName(this, tr("Load playlist"), filename, manager_->parser()->filters(PlaylistParser::Type::Load));

  if (filename.isNull()) return;

  s.setValue(kLastLoadPlaylist, filename);

  SetViewMode(ViewMode::Playlists);
  manager_->Load(filename);

}

void PlaylistContainer::SavePlaylist(const int id) {

  if (view_mode_ == ViewMode::Album) return;

  // Use the tab name as the suggested name, the playlist can be another than the current playlist when it's saved from the tab bar.
  const QString suggested_name = ui_->tab_bar->tabText(id == -1 ? ui_->tab_bar->currentIndex() : ui_->tab_bar->index_of(id));

  manager_->SaveWithUI(id, suggested_name);

}

void PlaylistContainer::ClearPlaylist() {}

void PlaylistContainer::CloseCurrentPlaylist() {

  if (view_mode_ == ViewMode::Album) {
    SetViewMode(ViewMode::Playlists);
    return;
  }
  ui_->tab_bar->CloseCurrentTab();

}

void PlaylistContainer::GoToNextPlaylistTab() {

  if (ui_->tab_bar->count() == 0) return;

  // Get the next tab's id
  int id_next = ui_->tab_bar->id_of((ui_->tab_bar->currentIndex() + 1) % ui_->tab_bar->count());
  // Switch to next tab
  manager_->SetCurrentPlaylist(id_next);

}

void PlaylistContainer::GoToPreviousPlaylistTab() {

  if (ui_->tab_bar->count() == 0) return;

  // Get the next tab's id
  int id_previous = ui_->tab_bar->id_of((ui_->tab_bar->currentIndex() + ui_->tab_bar->count() - 1) % ui_->tab_bar->count());
  // Switch to next tab
  manager_->SetCurrentPlaylist(id_previous);

}

void PlaylistContainer::GoToLastPlaylistTab() {

  if (ui_->tab_bar->count() == 0) return;
  const int id_last = ui_->tab_bar->id_of(ui_->tab_bar->count() - 1);
  if (id_last == manager_->current_id()) return;
  manager_->SetCurrentPlaylist(id_last);

}

void PlaylistContainer::GoToActivePlaylistTab() {

  const int active_id = manager_->active_id();

  // Do nothing if no playlist is currently playing: jumping to an arbitrary tab (e.g. the first one) would be surprising when the user asked to go to "the playing tab" and none exists.
  if (active_id == -1 || active_id == manager_->current_id()) return;

  manager_->SetCurrentPlaylist(active_id);

}

void PlaylistContainer::Save() {

  if (starting_up_ || (manager_ && manager_->IsAlbumPlaylist(manager_->current_id()))) return;

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kCurrentPlaylist, ui_->tab_bar->current_id());
  s.endGroup();

}

void PlaylistContainer::AddHeaderWidget(QWidget *widget) {

  ui_->layout_header->insertWidget(ui_->layout_header->indexOf(ui_->toolbar), widget, 0, Qt::AlignRight | Qt::AlignVCenter);

}

void PlaylistContainer::UpdateMenu() {

  // The menu is filled when it opens, since the undo and redo actions belong to the current playlist.
  menu_->clear();

  const auto add_actions = [this](const QList<QAction*> &actions) {
    bool added = false;
    for (QAction *action : actions) {
      if (!action) continue;
      if (!added && !menu_->isEmpty()) menu_->addSeparator();
      menu_->addAction(action);
      added = true;
    }
  };

  add_actions({ actions_.new_playlist, actions_.load_playlist, actions_.save_playlist, actions_.save_all_playlists });
  add_actions({ undo_, redo_ });
  add_actions({ actions_.shuffle_playlist, actions_.remove_duplicates, actions_.remove_unavailable, show_clear_ ? actions_.clear_playlist : nullptr });

}

void PlaylistContainer::MaybeUpdateFilter() {

  if (!ui_->toolbar->isVisible()) return;

  // delaying the filter update on small playlists is undesirable and an empty filter applies very quickly, too
  if (manager_->current()->rowCount() < kFilterDelayPlaylistSizeThreshold || ui_->search_field->text().isEmpty()) {
    UpdateFilter();
  }
  else {
    filter_timer_->start();
  }

}

void PlaylistContainer::UpdateFilter() {

  if (!ui_->toolbar->isVisible()) return;

  manager_->current()->filter()->SetFilterString(ui_->search_field->text());
  ui_->playlist->JumpToCurrentlyPlayingTrack();

  UpdateNoMatchesLabel();

}

void PlaylistContainer::UpdateNoMatchesLabel() {

  Playlist *playlist = manager_->current();
  const bool has_rows = playlist->rowCount() != 0;
  const bool has_results = playlist->filter()->rowCount() != 0;

  QString text;
  if (has_rows && !has_results) {
    text = tr("No matches found.  Clear the search box to show the whole playlist again.");
  }

  if (!text.isEmpty()) {
    no_matches_label_->setText(text);
    RepositionNoMatchesLabel(true);
    no_matches_label_->show();
  }
  else {
    no_matches_label_->hide();
  }

}

void PlaylistContainer::resizeEvent(QResizeEvent *e) {
  QWidget::resizeEvent(e);
  RepositionNoMatchesLabel();
}

void PlaylistContainer::FocusOnFilter(QKeyEvent *event) {

  if (ui_->toolbar->isVisible()) {
    ui_->search_field->setFocus();
    switch (event->key()) {
      case Qt::Key_Backspace:
        break;
      case Qt::Key_Escape:
        ui_->search_field->clear();
        break;
      default:
        ui_->search_field->setText(ui_->search_field->text() + event->text());
        break;
    }
  }

}

void PlaylistContainer::RepositionNoMatchesLabel(const bool force) {

  if (!force && !no_matches_label_->isVisible()) return;

  const int kBorder = 10;

  QPoint pos = ui_->playlist->viewport()->mapTo(ui_->playlist, QPoint(kBorder, kBorder));
  QSize size = ui_->playlist->viewport()->size();
  size.setWidth(size.width() - kBorder * 2);
  size.setHeight(size.height() - kBorder * 2);

  no_matches_label_->move(pos);
  no_matches_label_->resize(size);

}

void PlaylistContainer::SelectionChanged() {
  manager_->SelectionChanged(view()->selectionModel()->selection());
}

bool PlaylistContainer::eventFilter(QObject *objectWatched, QEvent *event) {

  if (objectWatched == ui_->search_field) {
    if (event->type() == QEvent::KeyPress) {
      QKeyEvent *e = static_cast<QKeyEvent*>(event);
      switch (e->key()) {
        // case Qt::Key_Up:
        case Qt::Key_Down:
        case Qt::Key_PageUp:
        case Qt::Key_PageDown:
        case Qt::Key_Return:
        case Qt::Key_Enter:
          view()->setFocus(Qt::OtherFocusReason);
          QApplication::sendEvent(ui_->playlist, event);
          return true;
        case Qt::Key_Escape:
          ui_->search_field->clear();
          return true;
        default:
          break;
      }
    }
  }
  return QWidget::eventFilter(objectWatched, event);

}
