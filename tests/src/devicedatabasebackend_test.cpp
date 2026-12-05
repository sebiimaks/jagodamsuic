/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include "gtest_include.h"

#include <QtGlobal>
#include <QString>
#include <QStringList>
#include <QMap>
#include <QVariant>
#include <QTemporaryDir>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSignalSpy>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/sqlquery.h"
#include "device/devicedatabasebackend.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class DeviceDatabaseBackendTest : public ::testing::Test {
 protected:
  void SetUp() override {

    ASSERT_TRUE(database_dir_.isValid());
    database_ = make_shared<Database>(nullptr, nullptr, database_dir_.filePath(u"strawberry.db"_s));
    ASSERT_TRUE(database_->startup_error().isEmpty()) << database_->startup_error().toStdString();
    backend_ = make_shared<DeviceDatabaseBackend>();
    backend_->Init(database_);

    device_.unique_id_ = u"test"_s;
    device_.friendly_name_ = u"Test device"_s;

  }

  void TearDown() override {
    database_->Close();
  }

  int DeviceCount() {
    QSqlDatabase db = database_->Connect();
    SqlQuery q(db);
    q.prepare(u"SELECT COUNT(*) FROM devices"_s);
    if (!q.Exec() || !q.next()) return -1;
    return q.value(0).toInt();
  }

  QStringList DeviceTables() {
    QSqlDatabase db = database_->Connect();
    return db.tables().filter(u"device_"_s);
  }

  QList<QVariantList> ReadRows(const QString &sql) {
    QSqlDatabase db = database_->Connect();
    SqlQuery q(db);
    const bool success = q.prepare(sql) && q.Exec();
    EXPECT_TRUE(success) << q.lastError().text().toStdString();
    QList<QVariantList> rows;
    if (!success) return rows;
    while (q.next()) {
      QVariantList row;
      for (int column = 0; column < q.columns(); ++column) row << q.value(column);
      rows << row;
    }
    return rows;
  }

  QTemporaryDir database_dir_;
  SharedPtr<Database> database_;
  SharedPtr<DeviceDatabaseBackend> backend_;
  DeviceDatabaseBackend::Device device_;
};

TEST_F(DeviceDatabaseBackendTest, AddDeviceAddsRowAndTables) {

  const int id = backend_->AddDevice(device_);

  ASSERT_NE(-1, id);
  EXPECT_EQ(1, DeviceCount());
  EXPECT_TRUE(DeviceTables().contains(QStringLiteral("device_%1_songs").arg(id))) << DeviceTables().join(u' ').toStdString();

}

// Regression test: when the transaction couldn't be started, the device row and its tables were saved outside of it, but the device wasn't connected.
TEST_F(DeviceDatabaseBackendTest, AddDeviceWithoutTransactionAddsNothing) {

  // A transaction which is already open on the same connection makes starting another one fail.
  QSqlDatabase db = database_->Connect();
  ASSERT_TRUE(db.transaction());

  QSignalSpy spy_error(&*database_, &Database::Error);
  const int id = backend_->AddDevice(device_);
  ASSERT_TRUE(db.commit());

  EXPECT_EQ(-1, id);
  EXPECT_EQ(0, DeviceCount());
  EXPECT_TRUE(DeviceTables().isEmpty()) << DeviceTables().join(u' ').toStdString();
  ASSERT_EQ(1, spy_error.count());
  EXPECT_TRUE(spy_error.at(0).at(0).toString().contains(device_.friendly_name_)) << spy_error.at(0).at(0).toString().toStdString();

}

TEST_F(DeviceDatabaseBackendTest, AlbumCoverOptionsAreSaved) {

  device_.albumcover_options_.copy = false;
  device_.albumcover_options_.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  device_.albumcover_options_.max_size = 500;
  const int id = backend_->AddDevice(device_);
  ASSERT_NE(-1, id);

  DeviceDatabaseBackend::DeviceList devices = backend_->GetAllDevices();
  ASSERT_EQ(1, devices.count());
  EXPECT_FALSE(devices.first().albumcover_options_.copy);
  EXPECT_EQ(MusicStorage::AlbumCoverType::AlbumDirectory, devices.first().albumcover_options_.type);
  EXPECT_EQ(500, devices.first().albumcover_options_.max_size);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.copy = true;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  albumcover_options.max_size = 1000;
  backend_->SetDeviceOptions(id, device_.friendly_name_, device_.icon_name_, device_.transcode_mode_, device_.transcode_format_, albumcover_options);

  devices = backend_->GetAllDevices();
  ASSERT_EQ(1, devices.count());
  EXPECT_TRUE(devices.first().albumcover_options_.copy);
  EXPECT_EQ(MusicStorage::AlbumCoverType::Embedded, devices.first().albumcover_options_.type);
  EXPECT_EQ(1000, devices.first().albumcover_options_.max_size);

}

// Devices saved before the album cover options were added copy the album covers as they are.
TEST_F(DeviceDatabaseBackendTest, AlbumCoverOptionsDefaultToCopyingAsIs) {

  const int id = backend_->AddDevice(device_);
  ASSERT_NE(-1, id);

  {
    QSqlDatabase db = database_->Connect();
    SqlQuery q(db);
    q.prepare(u"INSERT INTO devices (unique_id, friendly_name, schema_version) VALUES ('old', 'Old device', (SELECT schema_version FROM devices WHERE ROWID=:id))"_s);
    q.BindValue(u":id"_s, id);
    ASSERT_TRUE(q.Exec());
  }

  const DeviceDatabaseBackend::DeviceList devices = backend_->GetAllDevices();
  ASSERT_EQ(2, devices.count());
  int old_devices = 0;
  for (const DeviceDatabaseBackend::Device &device : devices) {
    if (device.unique_id_ != "old"_L1) continue;
    ++old_devices;
    EXPECT_TRUE(device.albumcover_options_.copy);
    EXPECT_EQ(MusicStorage::AlbumCoverType::PreserveAsIs, device.albumcover_options_.type);
    EXPECT_EQ(0, device.albumcover_options_.max_size);
  }
  EXPECT_EQ(1, old_devices);

}

// Exercise the real startup migration, rather than inserting an old device into an already upgraded schema.
TEST_F(DeviceDatabaseBackendTest, Schema30UpgradePreservesDevicesAndCollection) {

  device_.size_ = 123456789;
  device_.icon_name_ = u"drive-removable-media"_s;
  const int device_id = backend_->AddDevice(device_);
  ASSERT_NE(-1, device_id);
  DeviceDatabaseBackend::Device second_device = device_;
  second_device.unique_id_ = u"second"_s;
  second_device.friendly_name_ = u"Second device"_s;
  ASSERT_NE(-1, backend_->AddDevice(second_device));

  {
    QSqlDatabase db = database_->Connect();
    SqlQuery directory(db);
    ASSERT_TRUE(directory.prepare(u"INSERT INTO directories (ROWID, path, subdirs) VALUES (17, :path, 1)"_s));
    directory.BindValue(u":path"_s, database_dir_.filePath(u"library"_s));
    ASSERT_TRUE(directory.Exec());

    // The collection and device each have a song with metadata and user statistics to preserve.
    for (const QString &table : {u"songs"_s, QStringLiteral("device_%1_songs").arg(device_id)}) {
      SqlQuery song(db);
      ASSERT_TRUE(song.prepare(QStringLiteral("INSERT INTO %1 (ROWID, title, album, artist, directory_id, url, beginning, length, playcount, rating, cue_path, art_manual) VALUES (41, 'Title', 'Album', 'Artist', 17, :url, 123, 91000000000, 7, 0.8, :cue, :cover)").arg(table)));
      song.BindValue(u":url"_s, database_dir_.filePath(table + u".flac"_s));
      song.BindValue(u":cue"_s, database_dir_.filePath(table + u".cue"_s));
      song.BindValue(u":cover"_s, database_dir_.filePath(table + u".jpg"_s));
      ASSERT_TRUE(song.Exec());
    }

    // Schema 31 only adds three device columns. Rebuild that table with its exact schema-30 layout,
    // preserving row IDs and the device song tables, to model an existing installation.
    ASSERT_TRUE(db.transaction());
    const QStringList commands = QStringList()
        << u"CREATE TABLE devices_schema30 (unique_id TEXT NOT NULL, friendly_name TEXT, size INTEGER, icon TEXT, schema_version INTEGER NOT NULL DEFAULT 0, transcode_mode NOT NULL DEFAULT 3, transcode_format NOT NULL DEFAULT 5)"_s
        << u"INSERT INTO devices_schema30 (ROWID, unique_id, friendly_name, size, icon, schema_version, transcode_mode, transcode_format) SELECT ROWID, unique_id, friendly_name, size, icon, schema_version, transcode_mode, transcode_format FROM devices"_s
        << u"DROP TABLE devices"_s
        << u"ALTER TABLE devices_schema30 RENAME TO devices"_s
        << u"UPDATE schema_version SET version=30"_s;
    for (const QString &command : commands) {
      SqlQuery q(db);
      ASSERT_TRUE(q.prepare(command) && q.Exec()) << q.lastError().text().toStdString();
    }
    ASSERT_TRUE(db.commit());
    EXPECT_EQ(-1, db.record(u"devices"_s).indexOf(u"albumcover_copy"_s));
  }

  const QStringList preserved_queries = QStringList()
      << u"SELECT ROWID, unique_id, friendly_name, size, icon, schema_version, transcode_mode, transcode_format FROM devices ORDER BY ROWID"_s
      << u"SELECT ROWID, * FROM directories ORDER BY ROWID"_s
      << u"SELECT ROWID, * FROM songs ORDER BY ROWID"_s
      << QStringLiteral("SELECT ROWID, * FROM device_%1_songs ORDER BY ROWID").arg(device_id);
  QMap<QString, QList<QVariantList>> original_rows;
  for (const QString &query : preserved_queries) {
    original_rows.insert(query, ReadRows(query));
    ASSERT_FALSE(original_rows.value(query).isEmpty());
  }
  const QStringList original_device_tables = DeviceTables();

  database_->Close();
  backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(nullptr, nullptr, database_dir_.filePath(u"strawberry.db"_s));
  ASSERT_TRUE(database_->startup_error().isEmpty()) << database_->startup_error().toStdString();
  EXPECT_EQ(30, database_->startup_schema_version());
  backend_ = make_shared<DeviceDatabaseBackend>();
  backend_->Init(database_);

  EXPECT_EQ(QList<QVariantList>() << (QVariantList() << Database::kSchemaVersion), ReadRows(u"SELECT version FROM schema_version"_s));
  for (const QString &query : preserved_queries) {
    EXPECT_EQ(original_rows.value(query), ReadRows(query)) << query.toStdString();
  }
  EXPECT_EQ(original_device_tables, DeviceTables());

  const DeviceDatabaseBackend::DeviceList devices = backend_->GetAllDevices();
  ASSERT_EQ(2, devices.count());
  for (const DeviceDatabaseBackend::Device &device : devices) {
    EXPECT_TRUE(device.albumcover_options_.copy);
    EXPECT_EQ(MusicStorage::AlbumCoverType::PreserveAsIs, device.albumcover_options_.type);
    EXPECT_EQ(0, device.albumcover_options_.max_size);
  }
  // Reading devices must not mistake their retained per-device schema version for an obsolete device.
  EXPECT_EQ(original_device_tables, DeviceTables());

}

}  // namespace
