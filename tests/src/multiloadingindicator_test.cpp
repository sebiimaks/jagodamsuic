/*
 * Jagoda Music Player
 * Copyright 2026, jagodamsuic contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "gtest_include.h"

#include <thread>

#include <QCoreApplication>
#include <QImage>
#include <QMetaObject>
#include <QPalette>
#include <QSignalSpy>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/taskmanager.h"
#include "widgets/multiloadingindicator.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

TEST(MultiLoadingIndicatorTest, InitializesExistingTasksAndDisconnectsPreviousManager) {

  auto first = make_shared<TaskManager>();
  const int id = first->StartTask(u"Updating collection"_s);
  first->SetTaskProgress(id, 1, 4);
  MultiLoadingIndicator indicator;
  QSignalSpy status(&indicator, &MultiLoadingIndicator::StatusChanged);
  indicator.SetTaskManager(first);
  EXPECT_TRUE(indicator.has_status());
  EXPECT_EQ(u"Updating collection 25%..."_s, indicator.accessibleName());
  EXPECT_EQ(indicator.accessibleName(), indicator.toolTip());
  ASSERT_EQ(1, status.count());
  EXPECT_TRUE(status.first().first().toBool());

  auto second = make_shared<TaskManager>();
  indicator.SetTaskManager(second);
  EXPECT_FALSE(indicator.has_status());
  EXPECT_TRUE(indicator.toolTip().isEmpty());
  first->SetTaskProgress(id, 3);
  EXPECT_FALSE(indicator.has_status());
  EXPECT_TRUE(indicator.accessibleName().isEmpty());
  ASSERT_EQ(2, status.count());
  EXPECT_FALSE(status.last().first().toBool());

}

TEST(MultiLoadingIndicatorTest, QueuedMessagePersistsAndCompletionWaitsForRunningTasks) {

  auto manager = make_shared<TaskManager>();
  MultiLoadingIndicator indicator;
  indicator.SetTaskManager(manager);
  QSignalSpy status(&indicator, &MultiLoadingIndicator::StatusChanged);
  indicator.ShowMessage(u"Collection scan queued"_s, 0);
  QTest::qWait(60);
  EXPECT_TRUE(indicator.has_status());
  EXPECT_EQ(u"Collection scan queued"_s, indicator.accessibleName());

  const int task = manager->StartTask(u"Updating collection"_s);
  manager->SetTaskProgress(task, 3, 4);
  indicator.ShowMessage(u"Collection scan finished"_s, 30);
  // The completion timeout must not expire behind another running task.
  QTest::qWait(60);
  EXPECT_EQ(u"Updating collection 75%..."_s, indicator.accessibleName());
  manager->SetTaskFinished(task);
  EXPECT_TRUE(indicator.has_status());
  EXPECT_EQ(u"Collection scan finished"_s, indicator.accessibleName());
  EXPECT_TRUE(QTest::qWaitFor([&indicator]() { return !indicator.has_status(); }, 1000));
  EXPECT_TRUE(indicator.accessibleName().isEmpty());
  EXPECT_TRUE(indicator.toolTip().isEmpty());
  ASSERT_EQ(2, status.count());
  EXPECT_TRUE(status.first().first().toBool());
  EXPECT_FALSE(status.last().first().toBool());

}

TEST(MultiLoadingIndicatorTest, ProgressTextAndWaitingRequestAreShownWithRunningTask) {

  auto manager = make_shared<TaskManager>();
  MultiLoadingIndicator indicator;
  indicator.SetTaskManager(manager);
  const int task = manager->StartTask(u"Updating Music"_s);
  manager->SetTaskProgress(task, 1, 4, u"folder 2 of 4"_s);
  EXPECT_EQ(u"Updating Music: folder 2 of 4..."_s, indicator.accessibleName());

  // A request waiting for the running scan isn't hidden by it.
  indicator.ShowMessage(u"Collection update queued"_s, 0);
  EXPECT_EQ(u"Updating Music: folder 2 of 4... · Collection update queued"_s, indicator.accessibleName());

  // It's cleared when the request starts.
  indicator.ShowMessage(QString(), 0);
  EXPECT_EQ(u"Updating Music: folder 2 of 4..."_s, indicator.accessibleName());

  manager->SetTaskFinished(task);
  EXPECT_FALSE(indicator.has_status());

}

TEST(MultiLoadingIndicatorTest, AccessWarningSurvivesOtherTasksAndMessagesUntilRecovery) {

  auto manager = make_shared<TaskManager>();
  MultiLoadingIndicator indicator;
  indicator.SetTaskManager(manager);
  indicator.resize(140, 40);
  const QString warning = u"Access denied. Check permissions for the music folder. Cached tracks kept."_s;
  indicator.SetFallbackMessage(warning);
  EXPECT_TRUE(indicator.has_status());
  EXPECT_EQ(warning, indicator.accessibleName());
  EXPECT_EQ(warning, indicator.toolTip());

  indicator.ShowMessage(u"Collection update queued"_s, 0);
  EXPECT_EQ(u"Collection update queued"_s, indicator.accessibleName());
  const int task = manager->StartTask(u"Updating collection"_s);
  indicator.ShowMessage(QString(), 0);
  EXPECT_EQ(u"Updating collection..."_s, indicator.accessibleName());
  indicator.ShowMessage(u"Updated 2 tracks"_s, 30);
  manager->SetTaskFinished(task);
  EXPECT_EQ(u"Updated 2 tracks"_s, indicator.accessibleName());
  ASSERT_TRUE(QTest::qWaitFor([&indicator, &warning]() { return indicator.accessibleName() == warning; }, 1000));
  EXPECT_EQ(warning, indicator.toolTip());

  const int retry = manager->StartTask(u"Retrying collection"_s);
  indicator.SetFallbackMessage(QString());
  EXPECT_EQ(u"Retrying collection..."_s, indicator.accessibleName());
  manager->SetTaskFinished(retry);
  EXPECT_FALSE(indicator.has_status());
  EXPECT_TRUE(indicator.toolTip().isEmpty());

}

TEST(MultiLoadingIndicatorTest, FastWorkerTaskKeepsExplicitCompletionWhenProgressWasNeverPainted) {

  auto manager = make_shared<TaskManager>();
  MultiLoadingIndicator indicator;
  indicator.SetTaskManager(manager);
  indicator.ShowMessage(u"Collection scan queued"_s, 0);
  std::thread worker([&]() {
    const int task = manager->StartTask(u"Updating collection"_s);
    manager->SetTaskFinished(task);
    QMetaObject::invokeMethod(&indicator, [&indicator]() { indicator.ShowMessage(u"No changed songs found"_s, 0); }, Qt::QueuedConnection);
  });
  worker.join();
  // Both task notifications reach the UI after the task has already vanished.
  QCoreApplication::processEvents();
  EXPECT_TRUE(manager->GetTasks().isEmpty());
  EXPECT_TRUE(indicator.has_status());
  EXPECT_EQ(u"No changed songs found"_s, indicator.accessibleName());
  indicator.ShowMessage(QString(), 0);
  EXPECT_FALSE(indicator.has_status());

}

TEST(MultiLoadingIndicatorTest, StatusTextUsesWindowForegroundAndRetainsFullAccessibleText) {

  MultiLoadingIndicator indicator;
  QPalette palette = indicator.palette();
  palette.setColor(QPalette::Window, Qt::black);
  palette.setColor(QPalette::WindowText, Qt::cyan);
  indicator.setPalette(palette);
  indicator.setAutoFillBackground(true);
  const QString message = u"Collection scan finished: no changed songs found"_s;
  indicator.ShowMessage(message, 0);
  indicator.resize(170, 40);
  indicator.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&indicator));
  const QImage image = indicator.grab().toImage();
  int foreground_pixels = 0;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      const QColor pixel = image.pixelColor(x, y);
      if (pixel.red() < 30 && pixel.green() > 200 && pixel.blue() > 200) ++foreground_pixels;
    }
  }
  EXPECT_GT(foreground_pixels, 10);
  EXPECT_EQ(message, indicator.accessibleName());
  EXPECT_EQ(message, indicator.toolTip());

}
