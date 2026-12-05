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

#include <QtGlobal>

#include <algorithm>
#include <memory>
#include <utility>

#include <sqlite3.h>

#include <QCoreApplication>
#include <QByteArray>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileInfoList>
#include <QSettings>
#include <QSaveFile>
#include <QString>
#include <QStringList>
#include <QTemporaryFile>
#include <QUrl>

#include <kdsingleapplication.h>

#include "includes/scoped_ptr.h"
#include "core/logging.h"
#include "core/settings.h"
#include "core/standardpaths.h"
#include "strawberrymigration.h"

using namespace Qt::Literals::StringLiterals;
using std::make_unique;

namespace StrawberryMigration {

namespace {

constexpr char kStrawberryDatabaseFilename[] = "strawberry.db";
constexpr char kJagodaDatabaseFilename[] = "jagoda.db";
constexpr char kMigrationPending[] = "_StrawberryMigration/in_progress";
constexpr char kDatabaseStateSuffix[] = ".migration";

// The rollback journal or write-ahead log of a database can hold changes which aren't in the database file yet, so they go with it.
constexpr const char *kDatabaseJournalSuffixes[] = { "-journal", "-wal", "-shm" };
constexpr char kDatabaseBackupSuffix[] = ".bak";

constexpr const char *kCoverColumns[] = { "art_automatic", "art_manual" };

struct ApplicationIdentity {
  QString organization_name;
  QString organization_domain;
  QString application_name;
};

ApplicationIdentity CurrentIdentity() {
  return ApplicationIdentity{ QCoreApplication::organizationName(), QCoreApplication::organizationDomain(), QCoreApplication::applicationName() };
}

void SetIdentity(const ApplicationIdentity &identity) {
  QCoreApplication::setOrganizationName(identity.organization_name);
  QCoreApplication::setOrganizationDomain(identity.organization_domain);
  QCoreApplication::setApplicationName(identity.application_name);
}

Folders CurrentFolders() {

  Folders folders;
  folders.data = StandardPaths::WritableLocation(StandardPaths::StandardLocation::AppLocalDataLocation);
  folders.database = folders.data;
  folders.cache = StandardPaths::WritableLocation(StandardPaths::StandardLocation::CacheLocation);
  return folders;

}

// macOS keeps the state of open and save panels and the like in the application's settings, which doesn't mean the application was used.
bool IsSystemKey(const QString &key) {
  return key.startsWith("NS"_L1) || key.startsWith("Apple"_L1);
}

// Sets Strawberry's names while it's alive, so settings and folders are found the way Strawberry found them.
class StrawberryIdentityScope {
 public:
  StrawberryIdentityScope() : jagoda_identity_(CurrentIdentity()) {
    SetIdentity(ApplicationIdentity{ u"Strawberry"_s, u"strawberrymusicplayer.org"_s, u"Strawberry"_s });
  }
  ~StrawberryIdentityScope() {
    SetIdentity(jagoda_identity_);
  }

 private:
  Q_DISABLE_COPY_MOVE(StrawberryIdentityScope)
  const ApplicationIdentity jagoda_identity_;
};

bool HasSettings(QSettings &settings) {

  settings.setFallbacksEnabled(false);
  const QStringList keys = settings.allKeys();
  return std::any_of(keys.begin(), keys.end(), [](const QString &key) { return !IsSystemKey(key); });

}

bool MoveDirectoryContents(const QString &source, const QString &destination) {

  if (!QDir(source).isReadable()) {
    qLog(Error) << "Could not read" << source;
    return false;
  }
  if (!QDir().mkpath(destination)) {
    qLog(Error) << "Could not create" << destination;
    return false;
  }

  bool success = true;
  const QFileInfoList entries = QDir(source).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
  for (const QFileInfo &entry : entries) {
    const QString entry_source = entry.absoluteFilePath();
    const QString entry_destination = destination + u'/' + entry.fileName();
    if (entry.isDir() && !entry.isSymLink()) {
      if (QFileInfo::exists(entry_destination) || !QDir().rename(entry_source, entry_destination)) {
        if (!MoveDirectoryContents(entry_source, entry_destination)) {
          success = false;
        }
      }
    }
    else if (QFileInfo::exists(entry_destination)) {
      qLog(Warning) << "Not moving" << entry_source << "since" << entry_destination << "exists";
      success = false;
    }
    else if (!QFile::rename(entry_source, entry_destination)) {
      qLog(Error) << "Could not move" << entry_source << "to" << entry_destination;
      success = false;
    }
  }

  // Failed enumeration can look like an empty folder. Do not report completion
  // unless the source really is empty and can be removed. For a root symlink,
  // remove only the link after verifying the target, leaving its empty directory.
  if (QFileInfo(source).isSymLink()) {
    const QDir directory(source);
    if (!success || !directory.isReadable() ||
        !directory.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System) ||
        !QFile::remove(source)) success = false;
  }
  else if (!QDir().rmdir(source)) {
    success = false;
  }

  return success;

}

QString QuotedIdentifier(const QString &identifier) {
  return u'"' + QString(identifier).replace(u'"', "\"\""_L1) + u'"';
}

QStringList DatabaseTables(sqlite3 *connection, bool &success) {

  QStringList tables;
  sqlite3_stmt *statement = nullptr;
  success = sqlite3_prepare_v2(connection, "SELECT name FROM sqlite_master WHERE type = 'table'", -1, &statement, nullptr) == SQLITE_OK;
  if (success) {
    int result = SQLITE_OK;
    while ((result = sqlite3_step(statement)) == SQLITE_ROW) {
      tables << QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)));
    }
    success = result == SQLITE_DONE;
  }
  sqlite3_finalize(statement);
  return tables;

}

QStringList TableColumns(sqlite3 *connection, const QString &table, bool &success) {

  QStringList columns;
  const QByteArray sql = u"PRAGMA table_info(%1)"_s.arg(QuotedIdentifier(table)).toUtf8();
  sqlite3_stmt *statement = nullptr;
  success = sqlite3_prepare_v2(connection, sql.constData(), -1, &statement, nullptr) == SQLITE_OK;
  if (success) {
    int result = SQLITE_OK;
    while ((result = sqlite3_step(statement)) == SQLITE_ROW) {
      columns << QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(statement, 1)));
    }
    success = result == SQLITE_DONE;
  }
  sqlite3_finalize(statement);
  return columns;

}

QByteArray FileDigest(const QString &filename) {

  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) return QByteArray();
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!hash.addData(&file)) return QByteArray();
  return hash.result().toHex();

}

// The source may have been opened by Strawberry between attempts. Include its journals,
// since a WAL can change without changing the main database file.
QByteArray SourceDigest(const QString &filename) {

  QCryptographicHash hash(QCryptographicHash::Sha256);
  QStringList suffixes{ QString() };
  for (const char *suffix : kDatabaseJournalSuffixes) suffixes << QLatin1String(suffix);
  for (const QString &suffix : std::as_const(suffixes)) {
    const QString part = filename + suffix;
    if (!QFileInfo::exists(part)) {
      hash.addData(QByteArray("missing"));
      continue;
    }
    const QByteArray digest = FileDigest(part);
    if (digest.isEmpty()) return QByteArray();
    hash.addData(digest);
  }
  return hash.result().toHex();

}

bool HasJournal(const QString &filename) {

  for (const char *suffix : kDatabaseJournalSuffixes) {
    if (QFileInfo::exists(filename + QLatin1String(suffix))) return true;
  }
  return false;

}

bool ReadDatabaseState(const QString &filename, QJsonObject &state) {

  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) return false;
  const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
  if (!document.isObject()) return false;
  state = document.object();
  return state.value(u"version"_s).toInt() == 1 &&
         !state.value(u"source"_s).toString().isEmpty() &&
         !state.value(u"staging"_s).toString().isEmpty() &&
         state.value(u"source_digest"_s).toString().size() == 64 &&
         state.value(u"snapshot_digest"_s).toString().size() == 64;

}

bool WriteDatabaseState(const QString &filename, const QJsonObject &state) {

  QSaveFile file(filename);
  const QByteArray data = QJsonDocument(state).toJson(QJsonDocument::Compact);
  return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();

}

bool SnapshotDatabase(const QString &source, const QString &destination) {

  sqlite3 *source_connection = nullptr;
  sqlite3 *destination_connection = nullptr;
  // Open at the original name: SQLite must recover its hot journal or committed WAL
  // before copying. The backup API produces a standalone, consistent database.
  bool success = sqlite3_open_v2(source.toUtf8().constData(), &source_connection, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK &&
                 sqlite3_open_v2(destination.toUtf8().constData(), &destination_connection, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK;
  if (success) {
    sqlite3_busy_timeout(source_connection, 5000);
    sqlite3_backup *backup = sqlite3_backup_init(destination_connection, "main", source_connection, "main");
    success = backup && sqlite3_backup_step(backup, -1) == SQLITE_DONE;
    if (backup && sqlite3_backup_finish(backup) != SQLITE_OK) success = false;
    if (success) success = sqlite3_exec(destination_connection, "PRAGMA journal_mode=DELETE", nullptr, nullptr, nullptr) == SQLITE_OK;
  }
  if (!success) qLog(Error) << "Could not snapshot" << source;
  if (destination_connection && sqlite3_close(destination_connection) != SQLITE_OK) success = false;
  if (source_connection && sqlite3_close(source_connection) != SQLITE_OK) success = false;
  return success;

}

bool MoveCollectionDatabase(const Folders &source, const Folders &destination) {

  const QString state_filename = destination.data + u'/' + QLatin1String(kJagodaDatabaseFilename) + QLatin1String(kDatabaseStateSuffix);
  const QStringList directories{ source.database, source.data, destination.data };
  for (const QString &directory : directories) {
    if (QFileInfo(directory).exists() && (!QFileInfo(directory).isDir() || !QDir(directory).isReadable())) return false;
  }
  QString source_directory;
  if (QFileInfo::exists(state_filename)) {
    QJsonObject state;
    if (!ReadDatabaseState(state_filename, state)) return false;
    const QString filename = state.value(u"source"_s).toString();
    for (const QString &directory : directories) {
      if (filename == QFileInfo(directory + u'/' + QLatin1String(kStrawberryDatabaseFilename)).absoluteFilePath()) source_directory = directory;
    }
    if (source_directory.isEmpty()) return false;
  }
  else {
    QString canonical_source;
    for (const QString &directory : directories) {
      const QFileInfo file(directory + u'/' + QLatin1String(kStrawberryDatabaseFilename));
      if (!file.exists()) continue;
      if (!canonical_source.isEmpty() && file.canonicalFilePath() != canonical_source) {
        qLog(Error) << "More than one Strawberry collection exists; leaving both untouched";
        return false;
      }
      canonical_source = file.canonicalFilePath();
      source_directory = directory;
    }
    // An older interrupted rename can leave jagoda.db with strawberry.db-journal.
    // Without our state record ownership is uncertain: never open that database.
    for (const QString &directory : directories) {
      if (HasJournal(directory + u'/' + QLatin1String(kStrawberryDatabaseFilename)) &&
          !QFileInfo::exists(directory + u'/' + QLatin1String(kStrawberryDatabaseFilename))) return false;
    }
    if (source_directory.isEmpty()) return true;
  }
  return MoveDatabase(source_directory, destination.data, QStringList{ source.data, source.database });

}

}  // namespace

Folders StrawberryFolders() {

  Folders folders;
  {
    StrawberryIdentityScope strawberry_identity;
    folders = CurrentFolders();
  }
  // Strawberry kept its database in the data folder spelled in lower case.
  folders.database = QString(folders.data).replace(u"Strawberry"_s, u"strawberry"_s);
  return folders;

}

Result Migrate() {

  const Folders jagoda_folders = CurrentFolders();
  Settings jagoda_settings;

  const Folders strawberry_folders = StrawberryFolders();
  ScopedPtr<Settings> strawberry_settings;
  {
    StrawberryIdentityScope strawberry_identity;
    strawberry_settings = make_unique<Settings>();
  }

  if (!NeedsMove(jagoda_settings, *strawberry_settings, strawberry_folders)) {
    return Result::NothingToMove;
  }

  // Keep Strawberry's lock for the entire migration, including database recovery.
  KDSingleApplication strawberry(u"strawberry"_s, KDSingleApplication::Option::IncludeUsernameInSocketName);
  if (!strawberry.isPrimaryInstance()) {
    qLog(Error) << "Strawberry is running, so its settings and collection can't be moved to Jagoda";
    return Result::StrawberryRunning;
  }

  qLog(Info) << "Moving Strawberry's settings, collection and caches to Jagoda";

  const bool success = Move(*strawberry_settings, strawberry_folders, jagoda_settings, jagoda_folders);

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
  // The emptied settings file is removed with its folder, elsewhere the system keeps the settings.
  if (success && !HasSettings(*strawberry_settings)) {
    const QString settings_filename = strawberry_settings->fileName();
    strawberry_settings.reset();
    QFile::remove(settings_filename);
    QDir().rmdir(QFileInfo(settings_filename).absolutePath());
  }
#endif

  if (!success) {
    qLog(Error) << "Some of Strawberry's settings or files couldn't be moved to Jagoda";
    return Result::PartlyMoved;
  }

  qLog(Info) << "Moved Strawberry's settings, collection and caches to Jagoda";
  return Result::Moved;

}

bool NeedsMove(QSettings &jagoda_settings, QSettings &strawberry_settings, const Folders &strawberry_folders) {

  const bool jagoda_has_settings = HasSettings(jagoda_settings);
  if (jagoda_settings.status() != QSettings::NoError) return true;
  if (jagoda_settings.value(QLatin1String(kMigrationPending), false).toBool()) {
    return true;
  }

  if (jagoda_has_settings) {
    return false;
  }

  return HasSettings(strawberry_settings) || strawberry_settings.status() != QSettings::NoError || QFileInfo::exists(strawberry_folders.data + u'/' + QLatin1String(kStrawberryDatabaseFilename)) || QFileInfo::exists(strawberry_folders.database + u'/' + QLatin1String(kStrawberryDatabaseFilename));

}

bool Move(QSettings &strawberry_settings, const Folders &strawberry_folders, QSettings &jagoda_settings, const Folders &jagoda_folders) {

  // Parsing can return some keys while still reporting an error. Do not move files
  // or clear the original settings until the complete source was read successfully.
  strawberry_settings.allKeys();
  if (strawberry_settings.status() != QSettings::NoError) return false;
  jagoda_settings.allKeys();
  if (jagoda_settings.status() != QSettings::NoError) return false;

  // Settings may be copied before a crash, so their mere presence cannot mark completion.
  jagoda_settings.setFallbacksEnabled(false);
  jagoda_settings.setValue(QLatin1String(kMigrationPending), true);
  jagoda_settings.sync();
  if (jagoda_settings.status() != QSettings::NoError) return false;

  // Handle the database before generic file moves can separate it from its journal.
  if (!MoveCollectionDatabase(strawberry_folders, jagoda_folders) ||
      !MoveDirectory(strawberry_folders.data, jagoda_folders.data) ||
      !MoveDirectory(strawberry_folders.cache, jagoda_folders.cache)) return false;

  // Strawberry's emptied folders are removed, with the folder named after it they're in, when nothing else is in it.
  for (const QString &folder : { strawberry_folders.data, strawberry_folders.database, strawberry_folders.cache }) {
    QDir().rmdir(folder);
    QDir().rmdir(QFileInfo(folder).absolutePath());
  }

  if (!MoveSettings(strawberry_settings, jagoda_settings)) return false;

  const QString state_filename = jagoda_folders.data + u'/' + QLatin1String(kJagodaDatabaseFilename) + QLatin1String(kDatabaseStateSuffix);
  if (QFileInfo::exists(state_filename) && !QFile::remove(state_filename)) return false;
  jagoda_settings.remove(QLatin1String(kMigrationPending));
  jagoda_settings.sync();
  return jagoda_settings.status() == QSettings::NoError;

}

bool MoveSettings(QSettings &source, QSettings &destination) {

  source.setFallbacksEnabled(false);
  destination.setFallbacksEnabled(false);
  destination.allKeys();
  if (destination.status() != QSettings::NoError) return false;

  const QStringList keys = source.allKeys();
  if (source.status() != QSettings::NoError) {
    qLog(Error) << "Could not read the settings from" << source.fileName();
    return false;
  }
  for (const QString &key : keys) {
    if (key == QLatin1String(kMigrationPending)) continue;
    destination.setValue(key, source.value(key));
  }
  destination.sync();
  if (destination.status() != QSettings::NoError) {
    qLog(Error) << "Could not save the settings to" << destination.fileName();
    return false;
  }

  source.clear();
  source.sync();
  if (source.status() != QSettings::NoError) {
    qLog(Error) << "Could not remove the settings from" << source.fileName();
    return false;
  }

  qLog(Info) << "Moved" << keys.count() << "settings from" << source.fileName() << "to" << destination.fileName();

  return true;

}

bool MoveDirectory(const QString &source, const QString &destination) {

  if (!QFileInfo(source).isDir()) {
    return true;
  }
  if (!QDir(source).isReadable()) return false;

  if (!QFileInfo::exists(destination)) {
    QDir().mkpath(QFileInfo(destination).absolutePath());
    if (QDir().rename(source, destination)) {
      qLog(Info) << "Moved" << source << "to" << destination;
      return true;
    }
  }

  // The destination has files already, or is on another file system.
  return MoveDirectoryContents(source, destination);

}

bool MoveDatabase(const QString &source_directory, const QString &destination_directory, const QStringList &old_directories) {

  const QString source = QFileInfo(source_directory + u'/' + QLatin1String(kStrawberryDatabaseFilename)).absoluteFilePath();
  const QString destination = destination_directory + u'/' + QLatin1String(kJagodaDatabaseFilename);
  const QString state_filename = destination + QLatin1String(kDatabaseStateSuffix);
  QJsonObject state;
  if (QFileInfo::exists(state_filename)) {
    if (!ReadDatabaseState(state_filename, state) || state.value(u"source"_s).toString() != source) return false;
    if (QFileInfo::exists(source) && SourceDigest(source) != state.value(u"source_digest"_s).toString().toLatin1()) {
      qLog(Error) << "Strawberry's database changed since migration started; keeping both databases";
      return false;
    }
  }
  else {
    if (!QFileInfo::exists(source)) return !HasJournal(source);
    if (QFileInfo::exists(destination) || HasJournal(destination)) {
      qLog(Error) << "Keeping the existing database or journal at" << destination;
      return false;
    }
    if (!QDir().mkpath(destination_directory)) return false;

    QTemporaryFile snapshot(destination_directory + u"/.jagoda-migration-XXXXXX"_s);
    if (!snapshot.open()) return false;
    snapshot.close();
    if (!SnapshotDatabase(source, snapshot.fileName()) ||
        !RewriteCoverUrls(snapshot.fileName(), old_directories, destination_directory)) return false;
    const QByteArray source_digest = SourceDigest(source);
    const QByteArray snapshot_digest = FileDigest(snapshot.fileName());
    if (source_digest.isEmpty() || snapshot_digest.isEmpty()) return false;
    state = QJsonObject{
      { u"version"_s, 1 },
      { u"source"_s, source },
      { u"staging"_s, snapshot.fileName() },
      { u"source_digest"_s, QString::fromLatin1(source_digest) },
      { u"snapshot_digest"_s, QString::fromLatin1(snapshot_digest) }
    };
    if (!WriteDatabaseState(state_filename, state)) return false;
    // Once the durable record exists, keep its snapshot across crashes and failures.
    snapshot.setAutoRemove(false);
  }

  const QByteArray expected = state.value(u"snapshot_digest"_s).toString().toLatin1();
  if (!QFileInfo::exists(destination)) {
    const QString staging = state.value(u"staging"_s).toString();
    if (HasJournal(destination) || FileDigest(staging) != expected || !QFile::rename(staging, destination)) return false;
  }
  // Never adopt an unrelated destination, even when publication was interrupted.
  if (HasJournal(destination) || FileDigest(destination) != expected) return false;

  const QString backup_source = source + QLatin1String(kDatabaseBackupSuffix);
  if (QFileInfo::exists(backup_source) && !QFile::rename(backup_source, destination + QLatin1String(kDatabaseBackupSuffix))) return false;

  // The published snapshot contains recovered, committed data. Its original can now
  // be removed, without ever putting an unpaired database into use.
  if (QFileInfo::exists(source) && !QFile::remove(source)) return false;
  for (const char *suffix : kDatabaseJournalSuffixes) {
    const QString journal = source + QLatin1String(suffix);
    if (QFileInfo::exists(journal) && !QFile::remove(journal)) return false;
  }
  qLog(Info) << "Migrated" << source << "to" << destination;
  return true;

}

bool RewriteCoverUrls(const QString &database_filename, const QStringList &old_directories, const QString &new_directory) {

  if (!QFileInfo::exists(database_filename)) {
    return true;
  }

  // The covers are saved as encoded URLs, older versions saved decoded URLs or paths.
  QList<QPair<QByteArray, QByteArray>> prefixes;
  const QUrl new_url = QUrl::fromLocalFile(new_directory);
  for (const QString &old_directory : old_directories) {
    if (old_directory.isEmpty() || old_directory == new_directory) continue;
    const QUrl old_url = QUrl::fromLocalFile(old_directory);
    const QList<QPair<QString, QString>> forms = {
      { old_url.toString(QUrl::FullyEncoded), new_url.toString(QUrl::FullyEncoded) },
      { old_url.toString(), new_url.toString() },
      { old_directory, new_directory },
    };
    for (const QPair<QString, QString> &form : forms) {
      const QPair<QByteArray, QByteArray> prefix(QString(form.first + u'/').toUtf8(), QString(form.second + u'/').toUtf8());
      if (!prefixes.contains(prefix)) {
        prefixes << prefix;
      }
    }
  }
  if (prefixes.isEmpty()) {
    return true;
  }

  sqlite3 *connection = nullptr;
  if (sqlite3_open_v2(database_filename.toUtf8().constData(), &connection, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
    qLog(Error) << "Could not open" << database_filename << sqlite3_errmsg(connection);
    sqlite3_close(connection);
    return false;
  }

  bool success = sqlite3_exec(connection, "BEGIN", nullptr, nullptr, nullptr) == SQLITE_OK;
  int rows = 0;

  // The songs of the collection, the streaming services and the devices, and the playlist items, all have the cover columns.
  const QStringList tables = success ? DatabaseTables(connection, success) : QStringList();
  for (const QString &table : tables) {
    if (!success) break;
    const QStringList columns = TableColumns(connection, table, success);
    for (const char *column : kCoverColumns) {
      if (!success) break;
      if (!columns.contains(QLatin1String(column))) continue;
      const QByteArray sql = u"UPDATE %1 SET %2 = ?2 || substr(%2, length(?1) + 1) WHERE substr(%2, 1, length(?1)) = ?1"_s.arg(QuotedIdentifier(table), QLatin1String(column)).toUtf8();
      sqlite3_stmt *statement = nullptr;
      if (sqlite3_prepare_v2(connection, sql.constData(), -1, &statement, nullptr) != SQLITE_OK) {
        qLog(Error) << "Could not prepare" << sql << sqlite3_errmsg(connection);
        success = false;
        break;
      }
      for (const QPair<QByteArray, QByteArray> &prefix : std::as_const(prefixes)) {
        sqlite3_bind_text(statement, 1, prefix.first.constData(), static_cast<int>(prefix.first.size()), nullptr);
        sqlite3_bind_text(statement, 2, prefix.second.constData(), static_cast<int>(prefix.second.size()), nullptr);
        if (sqlite3_step(statement) != SQLITE_DONE) {
          qLog(Error) << "Could not update the covers in" << table << sqlite3_errmsg(connection);
          success = false;
          break;
        }
        rows += sqlite3_changes(connection);
        sqlite3_reset(statement);
      }
      sqlite3_finalize(statement);
    }
  }

  if (success) {
    success = sqlite3_exec(connection, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK;
  }
  if (success) {
    qLog(Info) << "Updated" << rows << "cover paths in" << database_filename;
  }
  else {
    qLog(Error) << "Could not update the cover paths in" << database_filename << sqlite3_errmsg(connection);
    sqlite3_exec(connection, "ROLLBACK", nullptr, nullptr, nullptr);
  }

  sqlite3_close(connection);

  return success;

}

}  // namespace StrawberryMigration
