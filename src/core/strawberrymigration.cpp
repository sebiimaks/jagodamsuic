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
#include <QList>
#include <QPair>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileInfoList>
#include <QSettings>
#include <QString>
#include <QStringList>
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

bool StrawberryIsRunning() {

  // Strawberry holds the lock and the socket a second start of it would hand over to.
  KDSingleApplication strawberry(u"strawberry"_s, KDSingleApplication::Option::IncludeUsernameInSocketName);
  return !strawberry.isPrimaryInstance();

}

bool MoveDirectoryContents(const QString &source, const QString &destination) {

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

  // The folder is only removed when everything in it was moved.
  QDir().rmdir(source);

  return success;

}

QString QuotedIdentifier(const QString &identifier) {
  return u'"' + QString(identifier).replace(u'"', "\"\""_L1) + u'"';
}

QStringList DatabaseTables(sqlite3 *connection) {

  QStringList tables;
  sqlite3_stmt *statement = nullptr;
  if (sqlite3_prepare_v2(connection, "SELECT name FROM sqlite_master WHERE type = 'table'", -1, &statement, nullptr) == SQLITE_OK) {
    while (sqlite3_step(statement) == SQLITE_ROW) {
      tables << QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)));
    }
  }
  sqlite3_finalize(statement);
  return tables;

}

QStringList TableColumns(sqlite3 *connection, const QString &table) {

  QStringList columns;
  const QByteArray sql = u"PRAGMA table_info(%1)"_s.arg(QuotedIdentifier(table)).toUtf8();
  sqlite3_stmt *statement = nullptr;
  if (sqlite3_prepare_v2(connection, sql.constData(), -1, &statement, nullptr) == SQLITE_OK) {
    while (sqlite3_step(statement) == SQLITE_ROW) {
      columns << QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(statement, 1)));
    }
  }
  sqlite3_finalize(statement);
  return columns;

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

  if (StrawberryIsRunning()) {
    qLog(Error) << "Strawberry is running, so its settings and collection can't be moved to Jagoda";
    return Result::StrawberryRunning;
  }

  qLog(Info) << "Moving Strawberry's settings, collection and caches to Jagoda";

  const bool success = Move(*strawberry_settings, strawberry_folders, jagoda_settings, jagoda_folders);

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
  // The emptied settings file is removed with its folder, elsewhere the system keeps the settings.
  if (!HasSettings(*strawberry_settings)) {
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

  if (HasSettings(jagoda_settings)) {
    return false;
  }

  return HasSettings(strawberry_settings) || QFileInfo::exists(strawberry_folders.data + u'/' + QLatin1String(kStrawberryDatabaseFilename)) || QFileInfo::exists(strawberry_folders.database + u'/' + QLatin1String(kStrawberryDatabaseFilename));

}

bool Move(QSettings &strawberry_settings, const Folders &strawberry_folders, QSettings &jagoda_settings, const Folders &jagoda_folders) {

  bool success = true;

  if (!MoveDirectory(strawberry_folders.data, jagoda_folders.data)) {
    success = false;
  }
  // After the data folder was moved, the database folder is left only where it's another folder.
  if (strawberry_folders.database != strawberry_folders.data && !MoveDatabase(strawberry_folders.database, jagoda_folders.data)) {
    success = false;
  }
  if (!MoveDatabase(jagoda_folders.data, jagoda_folders.data)) {
    success = false;
  }
  if (!RewriteCoverUrls(jagoda_folders.data + u'/' + QLatin1String(kJagodaDatabaseFilename), QStringList() << strawberry_folders.data << strawberry_folders.database, jagoda_folders.data)) {
    success = false;
  }

  if (!MoveDirectory(strawberry_folders.cache, jagoda_folders.cache)) {
    success = false;
  }

  // Strawberry's emptied folders are removed, with the folder named after it they're in, when nothing else is in it.
  for (const QString &folder : { strawberry_folders.data, strawberry_folders.database, strawberry_folders.cache }) {
    QDir().rmdir(folder);
    QDir().rmdir(QFileInfo(folder).absolutePath());
  }

  if (!MoveSettings(strawberry_settings, jagoda_settings)) {
    success = false;
  }

  return success;

}

bool MoveSettings(QSettings &source, QSettings &destination) {

  source.setFallbacksEnabled(false);
  destination.setFallbacksEnabled(false);

  const QStringList keys = source.allKeys();
  for (const QString &key : keys) {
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

bool MoveDatabase(const QString &source_directory, const QString &destination_directory) {

  const QString source = source_directory + u'/' + QLatin1String(kStrawberryDatabaseFilename);
  if (!QFileInfo::exists(source)) {
    return true;
  }

  const QString destination = destination_directory + u'/' + QLatin1String(kJagodaDatabaseFilename);
  if (QFileInfo::exists(destination)) {
    qLog(Error) << "Not moving" << source << "since" << destination << "exists";
    return false;
  }

  // Without a database, a journal left in the destination belongs to nothing, and would be applied to the moved database.
  for (const char *suffix : kDatabaseJournalSuffixes) {
    const QString stale_journal = destination + QLatin1String(suffix);
    if (QFileInfo::exists(stale_journal)) {
      qLog(Warning) << "Removing" << stale_journal << "which has no database";
      QFile::remove(stale_journal);
    }
  }

  if (!QDir().mkpath(destination_directory) || !QFile::rename(source, destination)) {
    qLog(Error) << "Could not move" << source << "to" << destination;
    return false;
  }
  qLog(Info) << "Moved" << source << "to" << destination;

  QStringList suffixes;
  for (const char *suffix : kDatabaseJournalSuffixes) {
    suffixes << QLatin1String(suffix);
  }
  suffixes << QLatin1String(kDatabaseBackupSuffix);

  bool success = true;
  for (const QString &suffix : std::as_const(suffixes)) {
    const QString suffix_source = source + suffix;
    if (!QFileInfo::exists(suffix_source)) continue;
    const QString suffix_destination = destination + suffix;
    if (QFileInfo::exists(suffix_destination)) {
      qLog(Warning) << "Not moving" << suffix_source << "since" << suffix_destination << "exists";
      success = false;
    }
    else if (!QFile::rename(suffix_source, suffix_destination)) {
      qLog(Error) << "Could not move" << suffix_source << "to" << suffix_destination;
      success = false;
    }
  }

  return success;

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
  if (sqlite3_open_v2(QFile::encodeName(database_filename).constData(), &connection, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
    qLog(Error) << "Could not open" << database_filename << sqlite3_errmsg(connection);
    sqlite3_close(connection);
    return false;
  }

  bool success = sqlite3_exec(connection, "BEGIN", nullptr, nullptr, nullptr) == SQLITE_OK;
  int rows = 0;

  // The songs of the collection, the streaming services and the devices, and the playlist items, all have the cover columns.
  const QStringList tables = DatabaseTables(connection);
  for (const QString &table : tables) {
    if (!success) break;
    const QStringList columns = TableColumns(connection, table);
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
