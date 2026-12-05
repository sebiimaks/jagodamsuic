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

#include "config.h"

#include "gtest_include.h"

#include <memory>
#include <sqlite3.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>

#include <kdsingleapplication.h>

#include "environmentvariablerestorer.h"
#include "core/settings.h"
#include "core/standardpaths.h"
#include "core/strawberrymigration.h"

using namespace Qt::Literals::StringLiterals;

namespace {

void WriteFile(const QString &filename, const QByteArray &data) {

  ASSERT_TRUE(QDir().mkpath(QFileInfo(filename).absolutePath()));
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  ASSERT_EQ(data.size(), file.write(data));

}

QByteArray ReadFile(const QString &filename) {

  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) return QByteArray();
  return file.readAll();

}

bool Exec(const QString &database_filename, const QString &sql) {

  if (!QDir().mkpath(QFileInfo(database_filename).absolutePath())) return false;
  sqlite3 *connection = nullptr;
  const bool success = sqlite3_open(database_filename.toUtf8().constData(), &connection) == SQLITE_OK && sqlite3_exec(connection, sql.toUtf8().constData(), nullptr, nullptr, nullptr) == SQLITE_OK;
  sqlite3_close(connection);
  return success;

}

// Returns the first column of the rows the query gives.
QStringList Values(const QString &database_filename, const char *sql) {

  QStringList values;
  sqlite3 *connection = nullptr;
  if (sqlite3_open_v2(database_filename.toUtf8().constData(), &connection, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
    sqlite3_stmt *statement = nullptr;
    if (sqlite3_prepare_v2(connection, sql, -1, &statement, nullptr) == SQLITE_OK) {
      while (sqlite3_step(statement) == SQLITE_ROW) {
        const unsigned char *text = sqlite3_column_text(statement, 0);
        values << (text ? QString::fromUtf8(reinterpret_cast<const char*>(text)) : QString());
      }
    }
    sqlite3_finalize(statement);
  }
  sqlite3_close(connection);
  return values;

}

QString SqlString(const QString &value) {
  return u'\'' + QString(value).replace(u'\'', "''"_L1) + u'\'';
}

QString EncodedUrl(const QString &filename) {
  return QUrl::fromLocalFile(filename).toString(QUrl::FullyEncoded);
}

constexpr char kSongsTable[] = "CREATE TABLE songs (url TEXT NOT NULL, art_automatic TEXT, art_manual TEXT);";
constexpr char kPendingSetting[] = "_StrawberryMigration/in_progress";

using SqliteHandle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

SqliteHandle OpenDatabase(const QString &filename) {
  sqlite3 *connection = nullptr;
  const int result = sqlite3_open(filename.toUtf8().constData(), &connection);
  SqliteHandle handle(connection, &sqlite3_close);
  if (result != SQLITE_OK) handle.reset();
  return handle;
}

// Copy a real crash image while the writer is alive; closing it afterwards only
// recovers/checkpoints the writer's files, leaving our isolated snapshot unchanged.
void MakeJournalSnapshot(const QString &filename, const bool wal) {

  ASSERT_TRUE(QDir().mkpath(QFileInfo(filename).absolutePath()));
  QTemporaryDir writer_directory;
  ASSERT_TRUE(writer_directory.isValid());
  const QString writer_filename = writer_directory.filePath(u"writer.db"_s);
  auto writer = OpenDatabase(writer_filename);
  ASSERT_NE(nullptr, writer.get());
  const char *sql = wal
      ? "CREATE TABLE songs (art_manual TEXT, payload TEXT); PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0; INSERT INTO songs VALUES ('file:///old/cover.jpg', 'committed');"
      : "PRAGMA cache_size=10; CREATE TABLE songs (art_manual TEXT, payload TEXT); WITH RECURSIVE c(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM c WHERE x<200) INSERT INTO songs SELECT 'file:///old/cover.jpg', printf('%01000d',1) FROM c; BEGIN; UPDATE songs SET payload=printf('%01000d',2);";
  ASSERT_EQ(SQLITE_OK, sqlite3_exec(writer.get(), sql, nullptr, nullptr, nullptr));
  ASSERT_EQ(SQLITE_OK, sqlite3_db_cacheflush(writer.get()));
  ASSERT_TRUE(QFile::copy(writer_filename, filename));
  const QString suffix = wal ? u"-wal"_s : u"-journal"_s;
  ASSERT_TRUE(QFile::copy(writer_filename + suffix, filename + suffix));

}

int settings_writes_before_failure = -1;

bool ReadTestSettings(QIODevice &device, QSettings::SettingsMap &settings) {
  QDataStream stream(&device);
  stream >> settings;
  return stream.status() == QDataStream::Ok;
}

bool WriteTestSettings(QIODevice &device, const QSettings::SettingsMap &settings) {
  if (settings_writes_before_failure == 0) return false;
  if (settings_writes_before_failure > 0) --settings_writes_before_failure;
  QDataStream stream(&device);
  stream << settings;
  return stream.status() == QDataStream::Ok;
}

QSettings::Format TestSettingsFormat() {
  static const QSettings::Format format = QSettings::registerFormat(u"migration-test"_s, ReadTestSettings, WriteTestSettings);
  return format;
}

class StrawberryMigrationTest : public ::testing::Test {
 protected:
  void SetUp() override {

    ASSERT_TRUE(temp_dir_.isValid());

    // The folders are in folders named after the program, like in the home folder, with a space like on macOS, since the covers are saved as encoded URLs.
    strawberry_folders_.data = temp_dir_.filePath(u"Application Support/Strawberry/Strawberry"_s);
    strawberry_folders_.database = strawberry_folders_.data;
    strawberry_folders_.cache = temp_dir_.filePath(u"Caches/Strawberry/Strawberry"_s);

    jagoda_folders_.data = temp_dir_.filePath(u"Application Support/Jagoda/Jagoda"_s);
    jagoda_folders_.database = jagoda_folders_.data;
    jagoda_folders_.cache = temp_dir_.filePath(u"Caches/Jagoda/Jagoda"_s);

  }

  void TearDown() override { settings_writes_before_failure = -1; }

  QString StrawberrySettingsFilename() const { return temp_dir_.filePath(u"Preferences/strawberry/strawberry.conf"_s); }
  QString JagodaSettingsFilename() const { return temp_dir_.filePath(u"Preferences/jagoda/jagoda.conf"_s); }

  QTemporaryDir temp_dir_;
  StrawberryMigration::Folders strawberry_folders_;
  StrawberryMigration::Folders jagoda_folders_;
};

TEST_F(StrawberryMigrationTest, NothingToMoveWithoutStrawberrySettingsOrCollection) {

  QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings jagoda_settings(JagodaSettingsFilename(), QSettings::IniFormat);

  EXPECT_FALSE(StrawberryMigration::NeedsMove(jagoda_settings, strawberry_settings, strawberry_folders_));

}

TEST_F(StrawberryMigrationTest, MovesStrawberrySettings) {

  QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
  strawberry_settings.setValue(u"Behaviour/language"_s, u"pl"_s);
  QSettings jagoda_settings(JagodaSettingsFilename(), QSettings::IniFormat);

  EXPECT_TRUE(StrawberryMigration::NeedsMove(jagoda_settings, strawberry_settings, strawberry_folders_));

}

TEST_F(StrawberryMigrationTest, MovesStrawberryCollectionWithoutSettings) {

  WriteFile(strawberry_folders_.data + u"/strawberry.db"_s, "database");
  QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings jagoda_settings(JagodaSettingsFilename(), QSettings::IniFormat);

  EXPECT_TRUE(StrawberryMigration::NeedsMove(jagoda_settings, strawberry_settings, strawberry_folders_));

}

TEST_F(StrawberryMigrationTest, NothingToMoveWhenJagodaHasSettings) {

  QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
  strawberry_settings.setValue(u"Behaviour/language"_s, u"pl"_s);
  QSettings jagoda_settings(JagodaSettingsFilename(), QSettings::IniFormat);
  jagoda_settings.setValue(u"Behaviour/language"_s, u"en"_s);

  EXPECT_FALSE(StrawberryMigration::NeedsMove(jagoda_settings, strawberry_settings, strawberry_folders_));

}

TEST_F(StrawberryMigrationTest, SystemKeysDontCountAsJagodaSettings) {

  QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
  strawberry_settings.setValue(u"Behaviour/language"_s, u"pl"_s);
  QSettings jagoda_settings(JagodaSettingsFilename(), QSettings::IniFormat);
  jagoda_settings.setValue(u"NSNavPanelExpandedSizeForOpenMode"_s, u"{800, 448}"_s);

  EXPECT_TRUE(StrawberryMigration::NeedsMove(jagoda_settings, strawberry_settings, strawberry_folders_));

}

TEST_F(StrawberryMigrationTest, MovesAllSettings) {

  {
    QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
    strawberry_settings.setValue(u"version"_s, 3);
    strawberry_settings.setValue(u"Behaviour/language"_s, u"pl"_s);
    strawberry_settings.setValue(u"MainWindow/geometry"_s, QByteArray("\x01\x00\xFF", 3));
    strawberry_settings.beginWriteArray(u"Collections"_s);
    strawberry_settings.setArrayIndex(0);
    strawberry_settings.setValue(u"name"_s, u"Music"_s);
    strawberry_settings.setArrayIndex(1);
    strawberry_settings.setValue(u"name"_s, u"Audiobooks"_s);
    strawberry_settings.endArray();
  }

  QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings jagoda_settings(JagodaSettingsFilename(), QSettings::IniFormat);
  ASSERT_TRUE(StrawberryMigration::MoveSettings(strawberry_settings, jagoda_settings));

  EXPECT_TRUE(strawberry_settings.allKeys().isEmpty());

  EXPECT_EQ(3, jagoda_settings.value(u"version"_s).toInt());
  EXPECT_EQ(u"pl"_s, jagoda_settings.value(u"Behaviour/language"_s).toString());
  EXPECT_EQ(QByteArray("\x01\x00\xFF", 3), jagoda_settings.value(u"MainWindow/geometry"_s).toByteArray());
  ASSERT_EQ(2, jagoda_settings.beginReadArray(u"Collections"_s));
  jagoda_settings.setArrayIndex(1);
  EXPECT_EQ(u"Audiobooks"_s, jagoda_settings.value(u"name"_s).toString());
  jagoda_settings.endArray();

  EXPECT_TRUE(ReadFile(JagodaSettingsFilename()).contains("language=pl"));
  EXPECT_FALSE(ReadFile(StrawberrySettingsFilename()).contains("language=pl"));

}

TEST_F(StrawberryMigrationTest, MovesAFolder) {

  WriteFile(strawberry_folders_.data + u"/collectionalbumcovers/a.jpg"_s, "cover");
  WriteFile(strawberry_folders_.data + u"/.hidden"_s, "hidden");

  ASSERT_TRUE(StrawberryMigration::MoveDirectory(strawberry_folders_.data, jagoda_folders_.data));

  EXPECT_FALSE(QFileInfo::exists(strawberry_folders_.data));
  EXPECT_EQ("cover", ReadFile(jagoda_folders_.data + u"/collectionalbumcovers/a.jpg"_s));
  EXPECT_EQ("hidden", ReadFile(jagoda_folders_.data + u"/.hidden"_s));

}

TEST_F(StrawberryMigrationTest, MovingAMissingFolderDoesNothing) {

  EXPECT_TRUE(StrawberryMigration::MoveDirectory(strawberry_folders_.cache, jagoda_folders_.cache));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.cache));

}

TEST_F(StrawberryMigrationTest, MovesIntoAFolderKeepingItsFiles) {

  WriteFile(strawberry_folders_.cache + u"/moodbar/a"_s, "strawberry a");
  WriteFile(strawberry_folders_.cache + u"/moodbar/b"_s, "strawberry b");
  WriteFile(strawberry_folders_.cache + u"/waveform/c"_s, "strawberry c");
  WriteFile(jagoda_folders_.cache + u"/moodbar/b"_s, "jagoda b");

  // The file Jagoda has already is kept, Strawberry's is left where it is.
  EXPECT_FALSE(StrawberryMigration::MoveDirectory(strawberry_folders_.cache, jagoda_folders_.cache));

  EXPECT_EQ("strawberry a", ReadFile(jagoda_folders_.cache + u"/moodbar/a"_s));
  EXPECT_EQ("jagoda b", ReadFile(jagoda_folders_.cache + u"/moodbar/b"_s));
  EXPECT_EQ("strawberry c", ReadFile(jagoda_folders_.cache + u"/waveform/c"_s));
  EXPECT_EQ("strawberry b", ReadFile(strawberry_folders_.cache + u"/moodbar/b"_s));
  EXPECT_FALSE(QFileInfo::exists(strawberry_folders_.cache + u"/moodbar/a"_s));
  EXPECT_FALSE(QFileInfo::exists(strawberry_folders_.cache + u"/waveform"_s));

}

TEST_F(StrawberryMigrationTest, SnapshotsTheDatabaseAndMovesItsBackup) {

  ASSERT_TRUE(Exec(jagoda_folders_.data + u"/strawberry.db"_s, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('song', '', 'cover');"_s));
  WriteFile(jagoda_folders_.data + u"/strawberry.db.bak"_s, "backup");

  ASSERT_TRUE(StrawberryMigration::MoveDatabase(jagoda_folders_.data, jagoda_folders_.data));

  EXPECT_EQ(QStringList{ u"cover"_s }, Values(jagoda_folders_.data + u"/jagoda.db"_s, "SELECT art_manual FROM songs"));
  EXPECT_EQ("backup", ReadFile(jagoda_folders_.data + u"/jagoda.db.bak"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db-wal"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/strawberry.db"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/strawberry.db-journal"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/strawberry.db.bak"_s));

}

TEST_F(StrawberryMigrationTest, DoesNotDeleteAnUnownedDestinationJournal) {

  ASSERT_TRUE(Exec(strawberry_folders_.data + u"/strawberry.db"_s, QLatin1String(kSongsTable)));
  WriteFile(jagoda_folders_.data + u"/jagoda.db-wal"_s, "unowned log");
  EXPECT_FALSE(StrawberryMigration::MoveDatabase(strawberry_folders_.data, jagoda_folders_.data));
  EXPECT_EQ("unowned log", ReadFile(jagoda_folders_.data + u"/jagoda.db-wal"_s));
  EXPECT_TRUE(QFileInfo::exists(strawberry_folders_.data + u"/strawberry.db"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db"_s));

}

TEST_F(StrawberryMigrationTest, KeepsJagodasDatabase) {

  WriteFile(jagoda_folders_.data + u"/strawberry.db"_s, "strawberry");
  WriteFile(jagoda_folders_.data + u"/strawberry.db-journal"_s, "strawberry journal");
  WriteFile(jagoda_folders_.data + u"/jagoda.db"_s, "jagoda");

  EXPECT_FALSE(StrawberryMigration::MoveDatabase(jagoda_folders_.data, jagoda_folders_.data));

  EXPECT_EQ("jagoda", ReadFile(jagoda_folders_.data + u"/jagoda.db"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db-journal"_s));
  EXPECT_EQ("strawberry", ReadFile(jagoda_folders_.data + u"/strawberry.db"_s));
  EXPECT_EQ("strawberry journal", ReadFile(jagoda_folders_.data + u"/strawberry.db-journal"_s));

}

TEST_F(StrawberryMigrationTest, RewritesCoverUrls) {

  const QString database = jagoda_folders_.data + u"/jagoda.db"_s;
  const QString old_covers = strawberry_folders_.data + u"/collectionalbumcovers/"_s;
  const QString new_covers = jagoda_folders_.data + u"/collectionalbumcovers/"_s;

  QString sql = QLatin1String(kSongsTable);
  sql += u"CREATE TABLE device_1_songs (url TEXT NOT NULL, art_automatic TEXT, art_manual TEXT);"_s;
  sql += u"CREATE TABLE playlist_items (playlist INTEGER, art_automatic TEXT);"_s;
  sql += u"CREATE TABLE playlists (name TEXT);"_s;
  sql += u"INSERT INTO songs VALUES ('file:///music/1.flac', %1, %2);"_s.arg(SqlString(EncodedUrl(old_covers + u"a.jpg"_s)), SqlString(EncodedUrl(u"/music/cover.jpg"_s)));
  // Older versions saved decoded URLs and paths.
  sql += u"INSERT INTO songs VALUES ('file:///music/2.flac', NULL, %1);"_s.arg(SqlString(QUrl::fromLocalFile(old_covers + u"b.jpg"_s).toString()));
  sql += u"INSERT INTO songs VALUES ('file:///music/3.flac', '', %1);"_s.arg(SqlString(old_covers + u"c.jpg"_s));
  // Not in Strawberry's folder, but in one whose name starts like it.
  sql += u"INSERT INTO songs VALUES ('file:///music/4.flac', '', %1);"_s.arg(SqlString(EncodedUrl(strawberry_folders_.data + u"X/d.jpg"_s)));
  sql += u"INSERT INTO device_1_songs VALUES ('file:///media/5.flac', '', %1);"_s.arg(SqlString(EncodedUrl(old_covers + u"e.jpg"_s)));
  sql += u"INSERT INTO playlist_items VALUES (1, %1);"_s.arg(SqlString(EncodedUrl(old_covers + u"f.jpg"_s)));
  sql += u"INSERT INTO playlists VALUES (%1);"_s.arg(SqlString(EncodedUrl(old_covers + u"g.jpg"_s)));
  ASSERT_TRUE(Exec(database, sql));

  ASSERT_TRUE(StrawberryMigration::RewriteCoverUrls(database, QStringList() << strawberry_folders_.data, jagoda_folders_.data));

  EXPECT_EQ(QStringList() << EncodedUrl(new_covers + u"a.jpg"_s) << QString() << QString() << QString(), Values(database, "SELECT art_automatic FROM songs ORDER BY url"));
  EXPECT_EQ(QStringList() << EncodedUrl(u"/music/cover.jpg"_s) << QUrl::fromLocalFile(new_covers + u"b.jpg"_s).toString() << new_covers + u"c.jpg"_s << EncodedUrl(strawberry_folders_.data + u"X/d.jpg"_s), Values(database, "SELECT art_manual FROM songs ORDER BY url"));
  EXPECT_EQ(QStringList() << EncodedUrl(new_covers + u"e.jpg"_s), Values(database, "SELECT art_manual FROM device_1_songs"));
  EXPECT_EQ(QStringList() << EncodedUrl(new_covers + u"f.jpg"_s), Values(database, "SELECT art_automatic FROM playlist_items"));
  // Only the cover columns are changed.
  EXPECT_EQ(QStringList() << EncodedUrl(old_covers + u"g.jpg"_s), Values(database, "SELECT name FROM playlists"));

}

TEST_F(StrawberryMigrationTest, MovesEverything) {

  const QString old_cover = strawberry_folders_.data + u"/collectionalbumcovers/a.jpg"_s;
  WriteFile(old_cover, "cover");
  ASSERT_TRUE(Exec(strawberry_folders_.data + u"/strawberry.db"_s, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('file:///music/1.flac', '', %1);"_s.arg(SqlString(EncodedUrl(old_cover)))));
  WriteFile(strawberry_folders_.cache + u"/networkcache/data9/x"_s, "cache");

  QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
  strawberry_settings.setValue(u"Behaviour/language"_s, u"pl"_s);
  QSettings jagoda_settings(JagodaSettingsFilename(), QSettings::IniFormat);

  ASSERT_TRUE(StrawberryMigration::NeedsMove(jagoda_settings, strawberry_settings, strawberry_folders_));
  ASSERT_TRUE(StrawberryMigration::Move(strawberry_settings, strawberry_folders_, jagoda_settings, jagoda_folders_));

  const QString new_cover = jagoda_folders_.data + u"/collectionalbumcovers/a.jpg"_s;
  EXPECT_EQ("cover", ReadFile(new_cover));
  EXPECT_EQ(QStringList() << EncodedUrl(new_cover), Values(jagoda_folders_.data + u"/jagoda.db"_s, "SELECT art_manual FROM songs"));
  EXPECT_EQ("cache", ReadFile(jagoda_folders_.cache + u"/networkcache/data9/x"_s));
  EXPECT_EQ(u"pl"_s, jagoda_settings.value(u"Behaviour/language"_s).toString());
  EXPECT_TRUE(strawberry_settings.allKeys().isEmpty());

  // Strawberry's folders are gone, with the folders named after it.
  EXPECT_FALSE(QFileInfo::exists(temp_dir_.filePath(u"Application Support/Strawberry"_s)));
  EXPECT_FALSE(QFileInfo::exists(temp_dir_.filePath(u"Caches/Strawberry"_s)));

  // On the next start there's nothing to move.
  EXPECT_FALSE(StrawberryMigration::NeedsMove(jagoda_settings, strawberry_settings, strawberry_folders_));

}

TEST_F(StrawberryMigrationTest, MovesTheDatabaseFromItsOwnFolder) {

  // On file systems that tell case apart, Strawberry's database was in another folder than the covers.
  strawberry_folders_.database = temp_dir_.filePath(u"Database/strawberry"_s);
  const QString old_cover = strawberry_folders_.data + u"/collectionalbumcovers/a.jpg"_s;
  WriteFile(old_cover, "cover");
  ASSERT_TRUE(Exec(strawberry_folders_.database + u"/strawberry.db"_s, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('file:///music/1.flac', '', %1);"_s.arg(SqlString(EncodedUrl(old_cover)))));

  QSettings strawberry_settings(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings jagoda_settings(JagodaSettingsFilename(), QSettings::IniFormat);

  ASSERT_TRUE(StrawberryMigration::NeedsMove(jagoda_settings, strawberry_settings, strawberry_folders_));
  ASSERT_TRUE(StrawberryMigration::Move(strawberry_settings, strawberry_folders_, jagoda_settings, jagoda_folders_));

  EXPECT_EQ(QStringList() << EncodedUrl(jagoda_folders_.data + u"/collectionalbumcovers/a.jpg"_s), Values(jagoda_folders_.data + u"/jagoda.db"_s, "SELECT art_manual FROM songs"));
  EXPECT_FALSE(QFileInfo::exists(temp_dir_.filePath(u"Database"_s)));

}

TEST_F(StrawberryMigrationTest, FailedFileMoveKeepsSettingsAndRetriesAfterRepair) {

  ASSERT_TRUE(Exec(strawberry_folders_.data + u"/strawberry.db"_s, QLatin1String(kSongsTable)));
  WriteFile(strawberry_folders_.cache + u"/pending-scrobbles"_s, "pending plays");
  WriteFile(jagoda_folders_.cache + u"/pending-scrobbles"_s, "existing destination");
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);

  EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(3, source.value(u"version"_s).toInt());
  EXPECT_FALSE(destination.contains(u"version"_s));
  EXPECT_TRUE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));
  EXPECT_EQ("pending plays", ReadFile(strawberry_folders_.cache + u"/pending-scrobbles"_s));
  EXPECT_EQ("existing destination", ReadFile(jagoda_folders_.cache + u"/pending-scrobbles"_s));

  ASSERT_TRUE(QFile::remove(jagoda_folders_.cache + u"/pending-scrobbles"_s));
  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ("pending plays", ReadFile(jagoda_folders_.cache + u"/pending-scrobbles"_s));
  EXPECT_EQ(3, destination.value(u"version"_s).toInt());
  EXPECT_TRUE(source.allKeys().isEmpty());
  EXPECT_FALSE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));

}

TEST_F(StrawberryMigrationTest, BlockedDataDestinationDoesNotClearSettingsOrDisableRetry) {

  ASSERT_TRUE(Exec(strawberry_folders_.data + u"/strawberry.db"_s, QLatin1String(kSongsTable)));
  WriteFile(jagoda_folders_.data, "blocks the destination folder");
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);

  EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(3, source.value(u"version"_s).toInt());
  EXPECT_TRUE(QFileInfo::exists(strawberry_folders_.data + u"/strawberry.db"_s));
  EXPECT_TRUE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));
  ASSERT_TRUE(QFile::remove(jagoda_folders_.data));
  EXPECT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));

}

TEST_F(StrawberryMigrationTest, RecoversHotRollbackJournalBeforePublishingSnapshot) {

  MakeJournalSnapshot(strawberry_folders_.data + u"/strawberry.db"_s, false);
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(QStringList{ u"1"_s }, Values(jagoda_folders_.data + u"/jagoda.db"_s, "SELECT DISTINCT CAST(payload AS INTEGER) FROM songs"));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db-journal"_s));

}

TEST_F(StrawberryMigrationTest, IncludesCommittedWalRowsInStandaloneSnapshot) {

  MakeJournalSnapshot(strawberry_folders_.data + u"/strawberry.db"_s, true);
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(QStringList{ u"committed"_s }, Values(jagoda_folders_.data + u"/jagoda.db"_s, "SELECT payload FROM songs"));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db-wal"_s));

}

TEST_F(StrawberryMigrationTest, BlocksLegacyInterruptedRenameWithoutOpeningDetachedJournalDatabase) {

  const QString old_database = jagoda_folders_.data + u"/strawberry.db"_s;
  const QString new_database = jagoda_folders_.data + u"/jagoda.db"_s;
  MakeJournalSnapshot(old_database, false);
  ASSERT_TRUE(QFile::rename(old_database, new_database));
  const QByteArray database_before = ReadFile(new_database);
  const QByteArray journal_before = ReadFile(old_database + u"-journal"_s);
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);

  EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_TRUE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));
  EXPECT_EQ(database_before, ReadFile(new_database));
  EXPECT_EQ(journal_before, ReadFile(old_database + u"-journal"_s));
  EXPECT_EQ(3, source.value(u"version"_s).toInt());

  // Explicitly restoring the original name pairs the journal again and permits recovery.
  ASSERT_TRUE(QFile::rename(new_database, old_database));
  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(QStringList{ u"1"_s }, Values(new_database, "SELECT DISTINCT CAST(payload AS INTEGER) FROM songs"));

}

TEST_F(StrawberryMigrationTest, ResumesPublishedSnapshotBeforeSourceCleanup) {

  ASSERT_TRUE(Exec(strawberry_folders_.data + u"/strawberry.db"_s, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('song', '', 'cover');"_s));
  WriteFile(strawberry_folders_.data + u"/strawberry.db.bak"_s, "original backup");
  WriteFile(jagoda_folders_.data + u"/jagoda.db.bak"_s, "existing backup");
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);

  ASSERT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  ASSERT_TRUE(QFileInfo::exists(strawberry_folders_.data + u"/strawberry.db"_s));
  ASSERT_TRUE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db"_s));
  ASSERT_TRUE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db.migration"_s));
  EXPECT_EQ("existing backup", ReadFile(jagoda_folders_.data + u"/jagoda.db.bak"_s));
  ASSERT_TRUE(QFile::remove(jagoda_folders_.data + u"/jagoda.db.bak"_s));
  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(QStringList{ u"cover"_s }, Values(jagoda_folders_.data + u"/jagoda.db"_s, "SELECT art_manual FROM songs"));
  EXPECT_FALSE(QFileInfo::exists(strawberry_folders_.data + u"/strawberry.db"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db.migration"_s));

}

TEST_F(StrawberryMigrationTest, ResumesCompletedStagingSnapshotBeforePublication) {

  const QString original = strawberry_folders_.data + u"/strawberry.db"_s;
  const QString published = jagoda_folders_.data + u"/jagoda.db"_s;
  ASSERT_TRUE(Exec(original, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('song', '', 'cover');"_s));
  const QByteArray original_bytes = ReadFile(original);
  ASSERT_TRUE(StrawberryMigration::MoveDatabase(strawberry_folders_.data, jagoda_folders_.data));
  const QJsonObject state = QJsonDocument::fromJson(ReadFile(published + u".migration"_s)).object();
  ASSERT_FALSE(state.isEmpty());
  // Recreate the boundary immediately after the state file was committed.
  ASSERT_TRUE(QFile::rename(published, state.value(u"staging"_s).toString()));
  WriteFile(original, original_bytes);
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);

  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(QStringList{ u"cover"_s }, Values(published, "SELECT art_manual FROM songs"));
  EXPECT_FALSE(QFileInfo::exists(original));

}

TEST_F(StrawberryMigrationTest, ChangedSourceWalIsNotDeletedOnResume) {

  const QString original = strawberry_folders_.data + u"/strawberry.db"_s;
  ASSERT_TRUE(Exec(original, QLatin1String(kSongsTable) + u"PRAGMA journal_mode=WAL; INSERT INTO songs VALUES ('first', '', '');"_s));
  WriteFile(original + u".bak"_s, "original backup");
  WriteFile(jagoda_folders_.data + u"/jagoda.db.bak"_s, "blocking backup");
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);
  ASSERT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  const QByteArray main_file_before = ReadFile(original);

  auto writer = OpenDatabase(original);
  ASSERT_NE(nullptr, writer.get());
  ASSERT_EQ(SQLITE_OK, sqlite3_exec(writer.get(), "PRAGMA wal_autocheckpoint=0; INSERT INTO songs VALUES ('new committed song', '', '');", nullptr, nullptr, nullptr));
  ASSERT_EQ(main_file_before, ReadFile(original));
  const QByteArray wal_before = ReadFile(original + u"-wal"_s);
  ASSERT_FALSE(wal_before.isEmpty());
  ASSERT_TRUE(QFile::remove(jagoda_folders_.data + u"/jagoda.db.bak"_s));
  EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(main_file_before, ReadFile(original));
  EXPECT_EQ(wal_before, ReadFile(original + u"-wal"_s));
  EXPECT_EQ(QStringList({ u"first"_s, u"new committed song"_s }), Values(original, "SELECT url FROM songs ORDER BY rowid"));

}

TEST_F(StrawberryMigrationTest, FailedSettingsWriteKeepsSourceAndRetries) {

  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);
  source.sync();
  {
    QSettings destination(JagodaSettingsFilename(), TestSettingsFormat());
    // Persist the pending marker, then fail the settings transfer.
    settings_writes_before_failure = 1;
    EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
    EXPECT_EQ(3, source.value(u"version"_s).toInt());
    EXPECT_TRUE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));
  }
  settings_writes_before_failure = -1;
  QSettings destination(JagodaSettingsFilename(), TestSettingsFormat());
  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(3, destination.value(u"version"_s).toInt());
  EXPECT_TRUE(source.allKeys().isEmpty());

}

TEST_F(StrawberryMigrationTest, ResumesWhenSettingsWereCopiedAndSourceClearedBeforeCrash) {

  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  destination.setValue(QLatin1String(kPendingSetting), true);
  destination.setValue(u"version"_s, 3);
  destination.sync();
  ASSERT_TRUE(source.allKeys().isEmpty());

  ASSERT_TRUE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));
  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(3, destination.value(u"version"_s).toInt());
  EXPECT_FALSE(destination.contains(QLatin1String(kPendingSetting)));
  EXPECT_FALSE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));

}

TEST_F(StrawberryMigrationTest, CoverRewriteFailureLeavesOriginalDatabaseAndSettings) {

  const QString original = strawberry_folders_.data + u"/strawberry.db"_s;
  const QString cover = EncodedUrl(strawberry_folders_.data + u"/collectionalbumcovers/a.jpg"_s);
  ASSERT_TRUE(Exec(original, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('song', '', %1); CREATE TRIGGER reject_cover_change BEFORE UPDATE ON songs BEGIN SELECT RAISE(ABORT, 'blocked'); END;"_s.arg(SqlString(cover))));
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);

  EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(QStringList{ cover }, Values(original, "SELECT art_manual FROM songs"));
  EXPECT_EQ(3, source.value(u"version"_s).toInt());
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db"_s));
  ASSERT_TRUE(Exec(original, u"DROP TRIGGER reject_cover_change;"_s));
  EXPECT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));

}

TEST_F(StrawberryMigrationTest, RewritesDatabaseInUnicodeUserPath) {

  strawberry_folders_.data = temp_dir_.filePath(u"José/音乐/Strawberry"_s);
  strawberry_folders_.database = strawberry_folders_.data;
  jagoda_folders_.data = temp_dir_.filePath(u"José/音乐/Jagoda"_s);
  jagoda_folders_.database = jagoda_folders_.data;
  const QString cover = strawberry_folders_.data + u"/collectionalbumcovers/żółw.jpg"_s;
  WriteFile(cover, "cover");
  ASSERT_TRUE(Exec(strawberry_folders_.data + u"/strawberry.db"_s, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('song', '', %1);"_s.arg(SqlString(EncodedUrl(cover)))));
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(QStringList{ EncodedUrl(jagoda_folders_.data + u"/collectionalbumcovers/żółw.jpg"_s) }, Values(jagoda_folders_.data + u"/jagoda.db"_s, "SELECT art_manual FROM songs"));

}

TEST_F(StrawberryMigrationTest, InvalidDatabaseIsNotReportedAsSuccessfullyRewritten) {

  const QString database = temp_dir_.filePath(u"broken.db"_s);
  WriteFile(database, "not a SQLite database");
  EXPECT_FALSE(StrawberryMigration::RewriteCoverUrls(database, QStringList{ strawberry_folders_.data }, jagoda_folders_.data));

}

TEST_F(StrawberryMigrationTest, MalformedSourceSettingsAreKeptWithoutMovingFiles) {

  const QByteArray malformed("[Good]\na=1\n[invalid\nb=2\n");
  WriteFile(StrawberrySettingsFilename(), malformed);
  ASSERT_TRUE(Exec(strawberry_folders_.data + u"/strawberry.db"_s, QLatin1String(kSongsTable)));
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  EXPECT_FALSE(StrawberryMigration::MoveSettings(source, destination));
  EXPECT_EQ(QSettings::FormatError, source.status());
  EXPECT_EQ(malformed, ReadFile(StrawberrySettingsFilename()));
  EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_TRUE(QFileInfo::exists(strawberry_folders_.data + u"/strawberry.db"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.data + u"/jagoda.db"_s));
  EXPECT_TRUE(destination.allKeys().isEmpty());

}

TEST_F(StrawberryMigrationTest, UnreadableDirectoryIsNotTreatedAsEmpty) {

  WriteFile(strawberry_folders_.cache + u"/pending-scrobbles"_s, "pending plays");
  const QFile::Permissions permissions = QFile::permissions(strawberry_folders_.cache);
  ASSERT_TRUE(QFile::setPermissions(strawberry_folders_.cache, QFile::Permissions()));
  const bool readable = QDir(strawberry_folders_.cache).isReadable();
  if (readable) {
    ASSERT_TRUE(QFile::setPermissions(strawberry_folders_.cache, permissions));
    GTEST_SKIP() << "This platform or account can still read directories without read permission";
  }
  const bool moved = StrawberryMigration::MoveDirectory(strawberry_folders_.cache, jagoda_folders_.cache);
  // Restore permissions before assertions, so test cleanup cannot leave an unreadable folder.
  ASSERT_TRUE(QFile::setPermissions(strawberry_folders_.cache, permissions));
  EXPECT_FALSE(moved);
  EXPECT_EQ("pending plays", ReadFile(strawberry_folders_.cache + u"/pending-scrobbles"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_folders_.cache));

}

TEST_F(StrawberryMigrationTest, EmptyMalformedSettingsStillStopStartupWithoutBeingRewritten) {

  const QByteArray malformed("[invalid\n");
  WriteFile(StrawberrySettingsFilename(), malformed);
  {
    QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
    QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
    ASSERT_TRUE(source.allKeys().isEmpty());
    EXPECT_TRUE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));
    EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
    EXPECT_EQ(malformed, ReadFile(StrawberrySettingsFilename()));
  }
  ASSERT_TRUE(QFile::remove(StrawberrySettingsFilename()));
  WriteFile(JagodaSettingsFilename(), malformed);
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  EXPECT_TRUE(StrawberryMigration::NeedsMove(destination, source, strawberry_folders_));
  EXPECT_FALSE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ(malformed, ReadFile(JagodaSettingsFilename()));

}

TEST_F(StrawberryMigrationTest, MovesThroughSourceDirectorySymlinksWithoutRemovingTheirTargets) {

  const QString data_target = temp_dir_.filePath(u"external-data"_s);
  const QString cache_target = temp_dir_.filePath(u"external-cache"_s);
  const QString old_cover = strawberry_folders_.data + u"/collectionalbumcovers/a.jpg"_s;
  ASSERT_TRUE(Exec(data_target + u"/strawberry.db"_s, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('song', '', %1);"_s.arg(SqlString(EncodedUrl(old_cover)))));
  WriteFile(data_target + u"/collectionalbumcovers/a.jpg"_s, "cover");
  WriteFile(cache_target + u"/pending-scrobbles"_s, "pending plays");
  ASSERT_TRUE(QDir().mkpath(QFileInfo(strawberry_folders_.data).absolutePath()));
  ASSERT_TRUE(QDir().mkpath(QFileInfo(strawberry_folders_.cache).absolutePath()));
  if (!QFile::link(data_target, strawberry_folders_.data) ||
      !QFile::link(cache_target, strawberry_folders_.cache) ||
      !QFileInfo(strawberry_folders_.data).isSymLink() ||
      !QFileInfo(strawberry_folders_.cache).isSymLink() ||
      !QFileInfo(strawberry_folders_.data).isDir() ||
      !QFileInfo(strawberry_folders_.cache).isDir()) {
    GTEST_SKIP() << "Directory symbolic links are not available on this platform";
  }
  ASSERT_TRUE(QDir().mkpath(jagoda_folders_.data));
  ASSERT_TRUE(QDir().mkpath(jagoda_folders_.cache));
  QSettings source(StrawberrySettingsFilename(), QSettings::IniFormat);
  QSettings destination(JagodaSettingsFilename(), QSettings::IniFormat);
  source.setValue(u"version"_s, 3);

  ASSERT_TRUE(StrawberryMigration::Move(source, strawberry_folders_, destination, jagoda_folders_));
  EXPECT_EQ("cover", ReadFile(jagoda_folders_.data + u"/collectionalbumcovers/a.jpg"_s));
  EXPECT_EQ("pending plays", ReadFile(jagoda_folders_.cache + u"/pending-scrobbles"_s));
  EXPECT_TRUE(QFileInfo(data_target).isDir());
  EXPECT_TRUE(QFileInfo(cache_target).isDir());
  EXPECT_TRUE(QDir(data_target).isEmpty());
  EXPECT_TRUE(QDir(cache_target).isEmpty());
  EXPECT_FALSE(QFileInfo(strawberry_folders_.data).isSymLink());
  EXPECT_FALSE(QFileInfo(strawberry_folders_.cache).isSymLink());

}

// StrawberryMigration::Migrate() moves the real settings and folders, found with the application's names.
// The test main keeps the settings in a temporary folder, and on Linux and BSD the data and cache folders too, but on macOS they're only in a temporary folder when the home folder is.
// So the tests check every place is in a temporary folder first, and are skipped otherwise, since they would move the files of the user running them.
class StrawberryMigrationPlacesTest : public ::testing::Test {
 protected:
  void SetUp() override {

    organization_name_ = QCoreApplication::organizationName();
    organization_domain_ = QCoreApplication::organizationDomain();
    application_name_ = QCoreApplication::applicationName();
    temporary_paths_ << QDir::cleanPath(QDir::tempPath()) << QFileInfo(QDir::tempPath()).canonicalFilePath();

    SetStrawberryIdentity();
    strawberry_data_ = StandardPaths::WritableLocation(StandardPaths::StandardLocation::AppLocalDataLocation);
    strawberry_cache_ = StandardPaths::WritableLocation(StandardPaths::StandardLocation::CacheLocation);
    const QString strawberry_settings_filename = Settings().fileName();
    SetJagodaIdentity();
    jagoda_data_ = StandardPaths::WritableLocation(StandardPaths::StandardLocation::AppLocalDataLocation);
    jagoda_cache_ = StandardPaths::WritableLocation(StandardPaths::StandardLocation::CacheLocation);
    const QString jagoda_settings_filename = Settings().fileName();

    for (const QString &path : { strawberry_data_, strawberry_cache_, strawberry_settings_filename, jagoda_data_, jagoda_cache_, jagoda_settings_filename }) {
      if (!IsTemporary(path)) {
        GTEST_SKIP() << path.toStdString() << " is not in a temporary folder, so the files of the user running the test would be moved";
      }
    }
    places_are_temporary_ = true;

    // Strawberry's lock is looked for in a temporary folder of its own, so a Strawberry the user is running isn't found.
    ASSERT_TRUE(lock_dir_.isValid());
    qputenv("TMPDIR", QFile::encodeName(lock_dir_.path()));

  }

  void TearDown() override {

    if (places_are_temporary_) {
      for (const QString &folder : { strawberry_data_, strawberry_cache_, jagoda_data_, jagoda_cache_ }) {
        QDir(folder).removeRecursively();
      }
      SetJagodaIdentity();
      Settings().clear();
      SetStrawberryIdentity();
      Settings().clear();
    }
    QCoreApplication::setOrganizationName(organization_name_);
    QCoreApplication::setOrganizationDomain(organization_domain_);
    QCoreApplication::setApplicationName(application_name_);

  }

  static void SetStrawberryIdentity() {
    QCoreApplication::setOrganizationName(u"Strawberry"_s);
    QCoreApplication::setOrganizationDomain(u"strawberrymusicplayer.org"_s);
    QCoreApplication::setApplicationName(u"Strawberry"_s);
  }

  static void SetJagodaIdentity() {
    QCoreApplication::setOrganizationName(u"Jagoda"_s);
    QCoreApplication::setOrganizationDomain(u"sebiimaks.github.io"_s);
    QCoreApplication::setApplicationName(u"Jagoda"_s);
  }

  bool IsTemporary(const QString &path) const {
    const QString clean_path = QDir::cleanPath(path);
    for (const QString &temporary_path : temporary_paths_) {
      if (!temporary_path.isEmpty() && clean_path.startsWith(temporary_path + u'/')) return true;
    }
    return false;
  }

  bool places_are_temporary_ = false;
  QString organization_name_;
  QString organization_domain_;
  QString application_name_;
  QStringList temporary_paths_;
  QString strawberry_data_;
  QString strawberry_cache_;
  QString jagoda_data_;
  QString jagoda_cache_;
  const EnvironmentVariableRestorer tmpdir_restorer_{"TMPDIR"};
  QTemporaryDir lock_dir_;
};

TEST_F(StrawberryMigrationPlacesTest, MovesStrawberrysPlacesToJagodas) {

  SetStrawberryIdentity();
  Settings().setValue(u"Behaviour/language"_s, u"pl"_s);
  SetJagodaIdentity();
  const QString old_cover = strawberry_data_ + u"/collectionalbumcovers/a.jpg"_s;
  WriteFile(old_cover, "cover");
  ASSERT_TRUE(Exec(strawberry_data_ + u"/strawberry.db"_s, QLatin1String(kSongsTable) + u"INSERT INTO songs VALUES ('file:///music/1.flac', '', %1);"_s.arg(SqlString(EncodedUrl(old_cover)))));
  WriteFile(strawberry_cache_ + u"/moodbar/x"_s, "mood");

  EXPECT_EQ(StrawberryMigration::Result::Moved, StrawberryMigration::Migrate());

  const QString new_cover = jagoda_data_ + u"/collectionalbumcovers/a.jpg"_s;
  EXPECT_EQ("cover", ReadFile(new_cover));
  EXPECT_EQ(QStringList() << EncodedUrl(new_cover), Values(jagoda_data_ + u"/jagoda.db"_s, "SELECT art_manual FROM songs"));
  EXPECT_EQ("mood", ReadFile(jagoda_cache_ + u"/moodbar/x"_s));
  EXPECT_EQ(u"pl"_s, Settings().value(u"Behaviour/language"_s).toString());
  EXPECT_FALSE(QFileInfo::exists(strawberry_data_));
  EXPECT_FALSE(QFileInfo::exists(strawberry_cache_));
  SetStrawberryIdentity();
  {
    Settings strawberry_settings;
    strawberry_settings.setFallbacksEnabled(false);
    EXPECT_TRUE(strawberry_settings.allKeys().isEmpty());
  }
  SetJagodaIdentity();

  // On the next start there's nothing to move.
  EXPECT_EQ(StrawberryMigration::Result::NothingToMove, StrawberryMigration::Migrate());

}

TEST_F(StrawberryMigrationPlacesTest, WaitsForStrawberryToQuit) {

  SetStrawberryIdentity();
  Settings().setValue(u"Behaviour/language"_s, u"pl"_s);
  SetJagodaIdentity();
  WriteFile(strawberry_data_ + u"/strawberry.db"_s, "database");

  const KDSingleApplication strawberry(u"strawberry"_s, KDSingleApplication::Option::IncludeUsernameInSocketName);
  ASSERT_TRUE(strawberry.isPrimaryInstance());

  EXPECT_EQ(StrawberryMigration::Result::StrawberryRunning, StrawberryMigration::Migrate());

  // Nothing was moved.
  EXPECT_EQ("database", ReadFile(strawberry_data_ + u"/strawberry.db"_s));
  EXPECT_FALSE(QFileInfo::exists(jagoda_data_));
  SetStrawberryIdentity();
  EXPECT_EQ(u"pl"_s, Settings().value(u"Behaviour/language"_s).toString());
  SetJagodaIdentity();
  Settings jagoda_settings;
  jagoda_settings.setFallbacksEnabled(false);
  EXPECT_TRUE(jagoda_settings.allKeys().isEmpty());

}

}  // namespace
