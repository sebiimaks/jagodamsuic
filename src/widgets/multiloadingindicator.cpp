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

#include <QtGlobal>
#include <QWidget>
#include <QList>
#include <QString>
#include <QStringList>
#include <QPainter>
#include <QPalette>
#include <QSize>
#include <QRect>
#include <QSizePolicy>
#include <QPaintEvent>
#include <QTimer>

#include "includes/shared_ptr.h"
#include "core/taskmanager.h"
#include "multiloadingindicator.h"
#include "widgets/busyindicator.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kVerticalPadding = 4;
constexpr int kHorizontalPadding = 6;
constexpr int kSpacing = 6;
}  // namespace

MultiLoadingIndicator::MultiLoadingIndicator(QWidget *parent)
    : QWidget(parent),
      task_manager_(nullptr),
      spinner_(new BusyIndicator(this)),
      message_timer_(new QTimer(this)),
      task_count_(-1),
      has_status_(false),
      message_timeout_ms_(0) {

  spinner_->move(kHorizontalPadding, kVerticalPadding);
  spinner_->hide();
  setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
  message_timer_->setSingleShot(true);
  QObject::connect(message_timer_, &QTimer::timeout, this, [this]() { ShowMessage(QString(), 0); });

}

QSize MultiLoadingIndicator::sizeHint() const {

  const int spinner_width = task_count_ > 0 ? spinner_->sizeHint().width() + kSpacing : 0;
  const int width = kHorizontalPadding * 2 + spinner_width + fontMetrics().horizontalAdvance(text_);
  const int height = kVerticalPadding * 2 + qMax(spinner_->sizeHint().height(), fontMetrics().height());

  return QSize(width, height);

}

void MultiLoadingIndicator::SetTaskManager(SharedPtr<TaskManager> task_manager) {

  if (task_manager_) QObject::disconnect(&*task_manager_, nullptr, this, nullptr);
  task_manager_ = task_manager;
  if (task_manager_) QObject::connect(&*task_manager_, &TaskManager::TasksChanged, this, &MultiLoadingIndicator::UpdateText);
  UpdateText();

}

void MultiLoadingIndicator::ShowMessage(const QString &message, const int timeout_ms) {

  message_timer_->stop();
  message_ = message;
  message_timeout_ms_ = qMax(0, timeout_ms);
  UpdateText();

}

void MultiLoadingIndicator::UpdateText() {

  const QList<TaskManager::Task> tasks = task_manager_ ? task_manager_->GetTasks() : QList<TaskManager::Task>();

  QStringList strings;
  strings.reserve(tasks.count());
  for (const TaskManager::Task &task : tasks) {
    QString task_text = task.name;
    if (!task_text.isEmpty()) task_text[0] = task_text[0].toLower();

    if (task.progress_max > 0) {
      int percentage = static_cast<int>(static_cast<float>(task.progress) / static_cast<float>(task.progress_max) * 100.0F);
      task_text += QStringLiteral(" %1%").arg(percentage);
    }

    strings << task_text;
  }

  text_ = strings.join(", "_L1);
  if (!text_.isEmpty()) {
    text_[0] = text_[0].toUpper();
    text_ += "..."_L1;
  }

  if (tasks.isEmpty()) {
    text_ = message_;
    if (!message_.isEmpty() && message_timeout_ms_ > 0 && !message_timer_->isActive()) {
      message_timer_->start(message_timeout_ms_);
    }
  }
  else {
    // Do not lose a completion message while another task occupies the header.
    message_timer_->stop();
  }
  spinner_->setVisible(!tasks.isEmpty());
  setToolTip(text_);
  setAccessibleName(text_);

  if (task_count_ != tasks.count()) {
    task_count_ = tasks.count();
    Q_EMIT TaskCountChange(static_cast<int>(tasks.count()));
  }

  const bool has_status = !tasks.isEmpty() || !message_.isEmpty();
  if (has_status_ != has_status) {
    has_status_ = has_status;
    Q_EMIT StatusChanged(has_status_);
  }

  update();
  updateGeometry();

}

void MultiLoadingIndicator::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e)

  QPainter p(this);
  p.setPen(palette().color(QPalette::WindowText));

  const int spinner_width = task_count_ > 0 ? spinner_->sizeHint().width() + kSpacing : 0;
  const QRect text_rect(
      kHorizontalPadding + spinner_width, kVerticalPadding,
      width() - kHorizontalPadding * 2 - spinner_width,
      height() - kVerticalPadding * 2);
  p.drawText(text_rect, Qt::TextSingleLine | Qt::AlignLeft, fontMetrics().elidedText(text_, Qt::ElideRight, text_rect.width()));  // NOLINT(bugprone-suspicious-enum-usage)

}
