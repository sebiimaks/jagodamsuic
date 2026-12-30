// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef APPLICATIONEXITTEST_H
#define APPLICATIONEXITTEST_H

#include <cstdlib>

#include "gtest_include.h"

#include <QCoreApplication>
#include <QDir>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

namespace ApplicationExitTest {

// The normal test main waits for workers before destroying the application.
// Exercise destruction with workers still running in a bounded, isolated child.
constexpr int kSuccess = 42;

inline bool RunInChild() {

  const auto *test = testing::UnitTest::GetInstance()->current_test_info();
  const QString name = QString::fromUtf8(test->test_suite_name()) + u'.' + QString::fromUtf8(test->name());
  constexpr char kChild[] = "JAGODA_APPLICATION_EXIT_TEST";
  if (qEnvironmentVariable(kChild) == name) return true;

  // The child exits without unwinding its stack, so the parent owns cleanup.
  QTemporaryDir dir(QDir::current().filePath(QStringLiteral("application-exit-XXXXXX")));
  if (!dir.isValid()) {
    ADD_FAILURE() << dir.errorString().toStdString();
    return false;
  }
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QLatin1String(kChild), name);
  env.insert(QStringLiteral("TMPDIR"), dir.path());
  env.insert(QStringLiteral("TMP"), dir.path());
  env.insert(QStringLiteral("TEMP"), dir.path());
  env.remove(QStringLiteral("GTEST_TOTAL_SHARDS"));
  env.remove(QStringLiteral("GTEST_SHARD_INDEX"));
  env.remove(QStringLiteral("GTEST_SHARD_STATUS_FILE"));
  QProcess child;
  child.setProcessEnvironment(env);
  child.setProcessChannelMode(QProcess::MergedChannels);
  child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--gtest_repeat=1"), QStringLiteral("--gtest_filter=") + name});
  if (!child.waitForFinished(15000)) {
    ADD_FAILURE() << child.errorString().toStdString() << " " << child.readAll().toStdString();
    child.kill();
    child.waitForFinished(5000);
  }
  else if (child.exitStatus() != QProcess::NormalExit || child.exitCode() != kSuccess) {
    ADD_FAILURE() << "Exit probe failed (" << child.exitCode() << ") " << child.readAll().toStdString();
  }
  return false;

}

// The child has explicitly destroyed the application on main's stack.
[[noreturn]] inline void Finish(const bool success) {
  std::_Exit(success && !testing::Test::HasFailure() ? kSuccess : EXIT_FAILURE);
}

}  // namespace ApplicationExitTest

#endif  // APPLICATIONEXITTEST_H
