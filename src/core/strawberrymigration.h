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

#ifndef STRAWBERRYMIGRATION_H
#define STRAWBERRYMIGRATION_H

#include <QString>
#include <QStringList>

class QSettings;

// Jagoda used to be called Strawberry, and kept its settings, collection and caches in Strawberry's places.
// On the first start they are moved to Jagoda's places, so Jagoda starts where Strawberry left off.
namespace StrawberryMigration {

struct Folders {
  // The collection database, the album covers, custom icons and the GStreamer registry.
  QString data;
  // The folder of the database, which Strawberry spelled in lower case, so it's another folder on file systems that tell case apart.
  QString database;
  // Pending scrobbles, moodbar and waveform data, and network and pixmap caches.
  QString cache;
};

enum class Result {
  // Jagoda has settings already, or Strawberry has nothing to move.
  NothingToMove,
  Moved,
  // The migration is incomplete. Quit without opening the collection, and retry next start.
  PartlyMoved,
  // Strawberry is running, so its files can't be moved yet, and Jagoda should quit.
  StrawberryRunning
};

// Strawberry's folders, found the way Strawberry found them.
Folders StrawberryFolders();

// Moves Strawberry's settings and folders to Jagoda's on the first start.
Result Migrate();

// The steps of Migrate(), which take the settings and folders, so they can be tested with temporary ones.

// Whether Jagoda starts for the first time, and Strawberry has settings or a collection to move.
bool NeedsMove(QSettings &jagoda_settings, QSettings &strawberry_settings, const Folders &strawberry_folders);

// Persists a pending marker, migrates the database and folders, then transfers settings.
// The marker keeps interrupted migrations retryable even if settings were already copied.
// Returns false when something was left in Strawberry's places.
bool Move(QSettings &strawberry_settings, const Folders &strawberry_folders, QSettings &jagoda_settings, const Folders &jagoda_folders);

bool MoveSettings(QSettings &source, QSettings &destination);

// Renames the folder in one step, or moves what's in it file by file, keeping files the destination has already.
bool MoveDirectory(const QString &source, const QString &destination);

// Recovers the original database with its journals, then publishes a standalone SQLite
// snapshot. A state file proves ownership on retry; unrelated destination files are kept.
// Optional cover prefixes are rewritten in the snapshot before it is published.
bool MoveDatabase(const QString &source_directory, const QString &destination_directory, const QStringList &old_directories = QStringList());

// The database refers to the album covers it saved by their full path, which changes with the data folder.
bool RewriteCoverUrls(const QString &database_filename, const QStringList &old_directories, const QString &new_directory);

}  // namespace StrawberryMigration

#endif  // STRAWBERRYMIGRATION_H
