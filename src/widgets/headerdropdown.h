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

#ifndef HEADERDROPDOWN_H
#define HEADERDROPDOWN_H

#include <QToolButton>
#include <QString>
#include <QStringList>

// The shared dropdown appearance for the collection and right-pane headers.
class HeaderDropdown : public QToolButton {
  Q_OBJECT

 public:
  explicit HeaderDropdown(QWidget *parent = nullptr);

  void SetLabel(const QString &label);
  // Reserve enough space for each option, so changing modes does not shift the header.
  void SetWidthLabels(const QStringList &labels);

  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

 protected:
  void paintEvent(QPaintEvent *e) override;
  void changeEvent(QEvent *e) override;

 private:
  QString label_;
  QStringList width_labels_;
};

#endif  // HEADERDROPDOWN_H
