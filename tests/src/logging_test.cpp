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

#include "gtest_include.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QString>
#include <QTemporaryDir>

#include "core/logging.h"

using namespace Qt::Literals::StringLiterals;

namespace {

QByteArray ReadFile(const QString &filename) {

  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) return QByteArray();
  return file.readAll();

}

// The log file is set once for the process, so this is the only test setting it.
TEST(LoggingTest, LogFileGetsTheLogAndKeepsTheLogOfThePreviousStart) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"Logs/jagoda.log"_s);
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Logs"_s)));
  {
    QFile previous_log(filename);
    ASSERT_TRUE(previous_log.open(QIODevice::WriteOnly));
    ASSERT_EQ(15, previous_log.write("previous start\n"));
  }

  ASSERT_TRUE(logging::SetLogFile(filename));
  qLog(Info) << "Logged to the file";
  qLog(Error) << "Error logged to the file";

  EXPECT_EQ("previous start\n", ReadFile(temp_dir.filePath(u"Logs/jagoda-previous.log"_s)));
  const QByteArray log = ReadFile(filename);
  EXPECT_TRUE(log.contains("Logged to the file"));
  EXPECT_TRUE(log.contains("Error logged to the file"));
  EXPECT_FALSE(log.contains("previous start"));

  EXPECT_FALSE(logging::SetLogFile(temp_dir.filePath(u"Logs/other.log"_s)));

}

}  // namespace
