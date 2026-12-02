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

#ifndef NOWPLAYINGSTRIP_H
#define NOWPLAYINGSTRIP_H

#include "config.h"

#include <QWidget>
#include <QString>
#include <QFont>
#include <QImage>
#include <QPixmap>
#include <QSize>
#include <QRect>

#include "core/song.h"

class QMenu;
class QToolButton;
class QPaintEvent;
class QResizeEvent;
class QContextMenuEvent;
class QMouseEvent;
class QDragEnterEvent;
class QDropEvent;
class AlbumCoverChoiceController;

// The song in the playing bar: a small album cover, the title, the artist and the album, and a badge with the format of the file, like "FLAC 24/96".
// Like the playing widget it replaces, it has the album cover actions in its context menu, shows the cover on a double click, and takes covers dropped on it.
class NowPlayingStrip : public QWidget {
  Q_OBJECT

 public:
  explicit NowPlayingStrip(QWidget *parent = nullptr);
  ~NowPlayingStrip() override;

  static constexpr int kCoverSize = 36;

  void Init(AlbumCoverChoiceController *album_cover_choice_controller);

  // The badge with the format of the file can be turned off in the settings.
  void SetFormatBadgeEnabled(const bool enabled);

  QString title_text() const { return title_text_; }
  QString subtitle_text() const { return subtitle_text_; }
  QToolButton *format_badge() const { return badge_; }
  bool has_cover() const { return !cover_image_.isNull(); }

  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

 public Q_SLOTS:
  void SongChanged(const Song &song);
  void Stopped();
  void AlbumCoverLoaded(const Song &song, const QImage &image);
  void SearchCoverInProgress();

 Q_SIGNALS:
  // The badge was clicked, to show the details of the song.
  void FormatBadgeClicked();

 protected:
  void paintEvent(QPaintEvent *e) override;
  void resizeEvent(QResizeEvent *e) override;
  void contextMenuEvent(QContextMenuEvent *e) override;
  void mouseDoubleClickEvent(QMouseEvent *e) override;
  void dragEnterEvent(QDragEnterEvent *e) override;
  void dropEvent(QDropEvent *e) override;

 private Q_SLOTS:
  void AutomaticCoverSearchDone();

 private:
  QRect CoverRect() const;
  QFont TitleFont() const;
  // The height of the title and the line below it.
  int TextHeight() const;
  void UpdateCoverPixmap();
  void UpdateBadge();

  AlbumCoverChoiceController *album_cover_choice_controller_;
  QMenu *menu_;
  QToolButton *badge_;
  Song song_;
  bool playing_;
  bool searching_cover_;
  bool format_badge_enabled_;
  QString title_text_;
  QString subtitle_text_;
  QImage cover_image_;
  QPixmap cover_pixmap_;
};

#endif  // NOWPLAYINGSTRIP_H
