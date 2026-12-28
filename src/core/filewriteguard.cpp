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

#ifdef HAVE_GIO
#  include <gio/gio.h>
#endif

#include <cstdio>
#include <memory>
#include <optional>
#include <utility>

#include <QtGlobal>
#ifdef Q_OS_UNIX
#  include <sys/stat.h>
#endif
#include <QByteArray>
#include <QByteArrayList>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QTemporaryFile>
#include <QString>

#include "core/logging.h"
#include "utilities/fileutils.h"
#include "filewriteguard.h"

using namespace Qt::Literals::StringLiterals;

namespace {

#if defined(HAVE_GIO) && defined(Q_OS_UNIX)

// The same limit as Linux has.
constexpr int kMaxLinks = 40;

struct GObjectUnref {
  void operator()(gpointer object) const { g_object_unref(object); }
};
using GFilePtr = std::unique_ptr<GFile, GObjectUnref>;
using GFileInfoPtr = std::unique_ptr<GFileInfo, GObjectUnref>;

// Returns the target of the link, or an empty string if the file is not a link.
std::optional<QByteArray> LinkTarget(GFile *file) {

  const GFileInfoPtr info(g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK "," G_FILE_ATTRIBUTE_STANDARD_SYMLINK_TARGET, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, nullptr, nullptr));
  if (!info) return std::nullopt;
  if (!g_file_info_get_is_symlink(info.get())) return QByteArray();

  const QByteArray target(g_file_info_get_symlink_target(info.get()));
  if (target.isEmpty()) return std::nullopt;
  return target;

}

GFilePtr RootDirectory(GFile *file) {

  GFilePtr root(g_file_dup(file));
  while (GFile *parent = g_file_get_parent(root.get())) {
    root.reset(parent);
  }

  return root;

}

// Follows the path from the directory, including links to directories, since ".." in the target of a link is relative to the real directory.
// Returns nullptr if there are too many links.
GFilePtr FollowPath(GFilePtr directory, const QByteArray &path, int &links) {

  GFilePtr current = path.startsWith('/') ? RootDirectory(directory.get()) : std::move(directory);
  const QByteArrayList names = path.split('/');
  for (const QByteArray &name : names) {
    if (name.isEmpty() || name == ".") continue;
    if (name == "..") {
      if (GFile *parent = g_file_get_parent(current.get())) {
        current.reset(parent);
      }
      continue;
    }
    GFilePtr child(g_file_get_child(current.get(), name.constData()));
    const auto target = LinkTarget(child.get());
    if (!target) return nullptr;
    if (target->isEmpty()) {
      current = std::move(child);
      continue;
    }
    if (++links > kMaxLinks) return nullptr;
    current = FollowPath(std::move(current), *target, links);
    if (!current) return nullptr;
  }

  return current;

}

// Some GVFS backends expose a symlink as a regular file via FUSE.
QString ResolveLinkWithGIO(const QString &filename) {

  const GFilePtr file(g_file_new_for_path(QFile::encodeName(filename).constData()));
  const auto target = LinkTarget(file.get());
  if (!target) return QString();
  if (target->isEmpty()) return filename;

  GFilePtr root = RootDirectory(file.get());
  const std::unique_ptr<char, decltype(&g_free)> path(g_file_get_relative_path(root.get(), file.get()), &g_free);
  if (!path) return QString();

  int links = 0;
  const GFilePtr resolved_file = FollowPath(std::move(root), QByteArray(path.get()), links);
  if (!resolved_file) return QString();

  const std::unique_ptr<char, decltype(&g_free)> resolved_filename(g_file_get_path(resolved_file.get()), &g_free);

  return resolved_filename ? QFile::decodeName(resolved_filename.get()) : QString();

}

#endif  // HAVE_GIO

QString ResolveLink(const QString &filename) {

#ifdef Q_OS_UNIX
  // Resolve local aliases before deciding whether the file is on a GVFS mount.
  const QString canonical_filename = QFileInfo(filename).canonicalFilePath();
  const QString resolved_filename = canonical_filename.isEmpty() ? filename : canonical_filename;

#ifdef HAVE_GIO
  if (Utilities::FilenameOnGVFS(resolved_filename)) {
    return ResolveLinkWithGIO(resolved_filename);
  }
#endif

  return resolved_filename;
#else
  return filename;
#endif

}

}  // namespace

FileWriteGuard::FileWriteGuard(const QString &filename)
    : original_filename_(filename),
      filename_(ResolveLink(filename)),
      working_filename_(filename),
      active_(filename_.isEmpty() || Utilities::FilenameOnGVFS(filename_)) {}

std::optional<FileWriteGuard::TargetVersion> FileWriteGuard::GetTargetVersion() const {

#ifdef Q_OS_UNIX
  struct stat file_stat {};
  if (filename_.isEmpty() || ::lstat(QFile::encodeName(filename_).constData(), &file_stat) != 0 || !S_ISREG(file_stat.st_mode)) return std::nullopt;
  const QFileInfo info(filename_);
  if (!info.isWritable()) return std::nullopt;
  return TargetVersion{static_cast<quint64>(file_stat.st_dev), static_cast<quint64>(file_stat.st_ino), file_stat.st_size, info.lastModified()};
#else
  return std::nullopt;
#endif

}

bool FileWriteGuard::Init() {

  if (!active_) return true;

  // A writable parent directory alone would allow a temporary copy to
  // replace a read-only original on a GVFS mount.
  original_version_ = GetTargetVersion();
  if (!original_version_) {
    qLog(Error) << "Could not find a writable file for" << original_filename_;
    return false;
  }

  // TagLib detects the type by extension. The actual target can be extensionless.
  temp_file_.setFileTemplate(QDir::tempPath() + "/jagoda_tag_XXXXXX."_L1 + QFileInfo(original_filename_).suffix());
  if (!temp_file_.open()) {
    qLog(Error) << "Failed to create temporary file for" << filename_ << ":" << temp_file_.errorString();
    return false;
  }
  working_filename_ = temp_file_.fileName();
  temp_file_.close();

  qLog(Debug) << "File" << filename_ << "is on a GVFS mount, editing via temporary file" << working_filename_;

  return Utilities::CopyFileContents(filename_, working_filename_);

}

bool FileWriteGuard::Commit() {

  if (!active_) return true;

  // Write to a temporary file in the same directory as the destination and then atomically rename it into place.
  // Copying directly over the destination would truncate it up front and leave it corrupted if the write failed partway; renaming means the original is only ever replaced by a complete file.
  // active_ is only set for GVFS paths (Linux), so std::rename here always operates on POSIX, where it atomically replaces an existing destination on the same filesystem.
  const QFileInfo fileinfo(filename_);

  // Capture the original file's permissions so they can be restored: QTemporaryFile creates the temporary file with restrictive (owner-only) permissions, and it would otherwise carry those over to the destination once renamed into place.
  const QFile::Permissions permissions = Utilities::FilePermissions(filename_);

  QTemporaryFile temp_file(fileinfo.absolutePath() + "/.jagoda_tag_XXXXXX"_L1);
  if (!temp_file.open()) {
    qLog(Error) << "Failed to create temporary file next to" << filename_ << ":" << temp_file.errorString();
    return false;
  }
  const QString temp_filename = temp_file.fileName();
  temp_file.close();

  if (!Utilities::CopyFileContents(working_filename_, temp_filename)) {
    return false;
  }

  // Restore the destination's original permissions on the temporary file before it replaces the destination.
  if (permissions != QFile::Permissions() && !QFile::setPermissions(temp_filename, permissions)) {
    qLog(Warning) << "Failed to restore permissions on" << temp_filename;
  }

  // A remote copy can take a long time. Abort if the link was redirected,
  // the file disappeared, or another editor replaced or modified it.
  if (!original_version_ || ResolveLink(original_filename_) != filename_ || GetTargetVersion() != original_version_) {
    qLog(Error) << "File changed while saving tags to" << original_filename_;
    return false;
  }

  if (std::rename(QFile::encodeName(temp_filename).constData(), QFile::encodeName(filename_).constData()) != 0) {
    qLog(Error) << "Failed to rename temporary file" << temp_filename << "to" << filename_;
    return false;
  }

  // The temporary file has been renamed over the destination, so don't try to remove it on destruction.
  temp_file.setAutoRemove(false);

  return true;

}
