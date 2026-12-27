/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2025, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef MULTILOADINGINDICATOR_H
#define MULTILOADINGINDICATOR_H

#include <QObject>
#include <QWidget>
#include <QSize>
#include <QString>

#include "includes/shared_ptr.h"

class QPaintEvent;
class QResizeEvent;
class QTimer;

class BusyIndicator;
class TaskManager;

class MultiLoadingIndicator : public QWidget {
  Q_OBJECT

 public:
  explicit MultiLoadingIndicator(QWidget *parent = nullptr);

  void SetTaskManager(SharedPtr<TaskManager> task_manager);
  // A zero timeout keeps the message until it is replaced or cleared, it's shown after the running tasks.
  // A timed message waits for the running tasks, and expires only after it can be shown.
  void ShowMessage(const QString &message, const int timeout_ms = 5000);
  // Remains until cleared, yielding to progress and temporary messages.
  void SetFallbackMessage(const QString &message);
  bool has_status() const { return has_status_; }

  QSize sizeHint() const override;

 Q_SIGNALS:
  void TaskCountChange(const int tasks);
  void StatusChanged(const bool has_status);

 protected:
  void paintEvent(QPaintEvent *e) override;
  void resizeEvent(QResizeEvent *e) override;

 private Q_SLOTS:
  void UpdateText();

 private:
  void PositionSpinner();

  SharedPtr<TaskManager> task_manager_;

  BusyIndicator *spinner_;
  QTimer *message_timer_;
  qint64 task_count_;
  bool has_status_;
  int message_timeout_ms_;
  QString message_;
  QString fallback_message_;
  QString text_;
};

#endif  // MULTILOADINGINDICATOR_H
