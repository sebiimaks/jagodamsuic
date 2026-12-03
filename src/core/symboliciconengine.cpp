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

#include <algorithm>
#include <cmath>

#include <QtMath>
#include <QGuiApplication>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QColor>
#include <QPalette>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizeF>

#include "core/appearance.h"
#include "core/themetokens.h"
#include "symboliciconengine.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The icons are drawn on a 24 by 24 grid with round 1.75 wide strokes, like common line icon sets.
constexpr qreal kGridSize = 24.0;
constexpr qreal kStrokeWidth = 1.75;
constexpr qreal kPi = 3.14159265358979323846;

// An icon as SVG path data, the outline is stroked and the filled part is filled, either can be empty.
struct IconData {
  const char *name;
  const char *stroke;
  const char *fill;
};

constexpr IconData kIcons[] = {
  { "symbolic-now-playing", "M4 12h1.5M8 8.5v7M12 5v14M16 8.5v7M19.5 11v2", nullptr },
  { "symbolic-collection", "M5.5 4.5v15M10 4.5v15M14.3 5.3l4.4 14.2", nullptr },
  { "symbolic-queue", "M4 6h15M4 11h15M4 16h8M15.5 14.5v6l4.5-3z", "M15.5 14.5v6l4.5-3z" },
  { "symbolic-playlists", "M4 6h11M4 11h11M4 16h6M18.25 18V9.5l2.5.8M13.75 18a2.25 2.25 0 1 0 4.5 0a2.25 2.25 0 1 0-4.5 0", nullptr },
  { "symbolic-smart-playlists", "M4 7h7M4 12h7M4 17h6M17 4.5l1.1 2.9 2.9 1.1-2.9 1.1-1.1 2.9-1.1-2.9-2.9-1.1 2.9-1.1z", nullptr },
  { "symbolic-files", "M3.5 7.5A1.5 1.5 0 0 1 5 6h4.2l2 2H19a1.5 1.5 0 0 1 1.5 1.5v8A1.5 1.5 0 0 1 19 19H5a1.5 1.5 0 0 1-1.5-1.5z", nullptr },
  { "symbolic-radios", "M5.6 5.6a9 9 0 0 0 0 12.8M18.4 5.6a9 9 0 0 1 0 12.8M8.5 8.5a5 5 0 0 0 0 7M15.5 8.5a5 5 0 0 1 0 7M10.4 12a1.6 1.6 0 1 0 3.2 0a1.6 1.6 0 1 0-3.2 0", nullptr },
  { "symbolic-devices", "M9.5 9.5h5a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2h-5a2 2 0 0 1-2-2v-7a2 2 0 0 1 2-2zM9.5 9.5V4h5v5.5", nullptr },
  { "symbolic-settings", "M4 7h9M17 7h3M4 17h3M11 17h9M13 7a2 2 0 1 0 4 0a2 2 0 1 0-4 0M7 17a2 2 0 1 0 4 0a2 2 0 1 0-4 0", nullptr },
  { "symbolic-menu", "M4 7h16M4 12h16M4 17h16", nullptr },
  { "symbolic-more", nullptr, "M4.5 12a1.5 1.5 0 1 0 3 0a1.5 1.5 0 1 0-3 0zM10.5 12a1.5 1.5 0 1 0 3 0a1.5 1.5 0 1 0-3 0zM16.5 12a1.5 1.5 0 1 0 3 0a1.5 1.5 0 1 0-3 0z" },
  { "symbolic-add", "M12 5.5v13M5.5 12h13", nullptr },
  { "symbolic-search", "M4.5 11a6.5 6.5 0 1 0 13 0a6.5 6.5 0 1 0-13 0M20 20l-4.2-4.2", nullptr },
  { "symbolic-panel", "M6 4.5h12a2.5 2.5 0 0 1 2.5 2.5v10a2.5 2.5 0 0 1-2.5 2.5H6a2.5 2.5 0 0 1-2.5-2.5V7A2.5 2.5 0 0 1 6 4.5zM9.5 4.5v15", nullptr },
  { "symbolic-view-options", "M4 7h16M7 12h10M10 17h4", nullptr },
  { "symbolic-previous", "M18 6.5v11L10 12zM6.5 6.5v11", "M18 6.5v11L10 12z" },
  { "symbolic-next", "M6 6.5v11l8-5.5zM17.5 6.5v11", "M6 6.5v11l8-5.5z" },
  { "symbolic-play", "M8.5 6v12l9.5-6z", "M8.5 6v12l9.5-6z" },
  { "symbolic-pause", nullptr, "M8.5 5a1.6 1.6 0 0 1 1.6 1.6v10.8a1.6 1.6 0 0 1-3.2 0V6.6A1.6 1.6 0 0 1 8.5 5zM15.5 5a1.6 1.6 0 0 1 1.6 1.6v10.8a1.6 1.6 0 0 1-3.2 0V6.6A1.6 1.6 0 0 1 15.5 5z" },
  { "symbolic-stop", nullptr, "M8.5 6.5h7a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2h-7a2 2 0 0 1-2-2v-7a2 2 0 0 1 2-2z" },
  { "symbolic-shuffle", "M4 7h3c5 0 5 10 10 10h3M4 17h3c1.5 0 2.55-.9 3.42-2.16M13.58 9.16C14.45 7.9 15.5 7 17 7h3M17.5 4.5L20 7l-2.5 2.5M17.5 14.5l2.5 2.5-2.5 2.5", nullptr },
  { "symbolic-repeat", "M17 4l3 3-3 3M4 11v-1a3 3 0 0 1 3-3h13M7 20l-3-3 3-3M20 13v1a3 3 0 0 1-3 3H4", nullptr },
  { "symbolic-love", "M12 19.5c0 0-7.5-4.6-7.5-10.1A4.1 4.1 0 0 1 12 7.3a4.1 4.1 0 0 1 7.5 2.1c0 5.5-7.5 10.1-7.5 10.1z", nullptr },
  { "symbolic-love-filled", "M12 19.5c0 0-7.5-4.6-7.5-10.1A4.1 4.1 0 0 1 12 7.3a4.1 4.1 0 0 1 7.5 2.1c0 5.5-7.5 10.1-7.5 10.1z", "M12 19.5c0 0-7.5-4.6-7.5-10.1A4.1 4.1 0 0 1 12 7.3a4.1 4.1 0 0 1 7.5 2.1c0 5.5-7.5 10.1-7.5 10.1z" },
  { "symbolic-volume", "M4.5 9.5h3l4.5-4v13l-4.5-4h-3zM15.5 9a4.2 4.2 0 0 1 0 6M18.2 6.5a8 8 0 0 1 0 11", "M4.5 9.5h3l4.5-4v13l-4.5-4h-3z" },
  { "symbolic-volume-muted", "M4.5 9.5h3l4.5-4v13l-4.5-4h-3zM16 9.5l5 5M21 9.5l-5 5", "M4.5 9.5h3l4.5-4v13l-4.5-4h-3z" },
  { "symbolic-star", "M12 4L14.18 9.51L20.08 9.87L15.52 13.64L17 19.38L12 16.2L7 19.38L8.48 13.64L3.92 9.87L9.83 9.51Z", nullptr },
  { "symbolic-star-filled", "M12 4L14.18 9.51L20.08 9.87L15.52 13.64L17 19.38L12 16.2L7 19.38L8.48 13.64L3.92 9.87L9.83 9.51Z", "M12 4L14.18 9.51L20.08 9.87L15.52 13.64L17 19.38L12 16.2L7 19.38L8.48 13.64L3.92 9.87L9.83 9.51Z" },
  { "symbolic-chevron-down", "M6 9l6 6 6-6", nullptr },
  { "symbolic-chevron-up", "M6 15l6-6 6 6", nullptr },
  { "symbolic-chevron-right", "M9 6l6 6-6 6", nullptr },
  { "symbolic-chevrons-left", "M11 7l-5 5 5 5M18 7l-5 5 5 5", nullptr },
  { "symbolic-close", "M6.5 6.5l11 11M17.5 6.5l-11 11", nullptr },
  { "symbolic-eject", "M12 5.5L5.5 13h13zM5.5 17.5h13", "M12 5.5L5.5 13h13z" },
  { "symbolic-info", "M3.5 12a8.5 8.5 0 1 0 17 0a8.5 8.5 0 1 0-17 0M12 11v5M12 8h.01", nullptr },
  { "symbolic-playing", "M6 17v-4M10 17V9M14 17V7M18 17v-6", nullptr },
};

struct IconPaths {
  QPainterPath stroke;
  QPainterPath fill;
};

void SkipSeparators(const char **data) {

  while (**data == ' ' || **data == ',' || **data == '\t' || **data == '\n' || **data == '\r') ++*data;

}

bool IsCommand(const char c) {

  switch (c) {
    case 'M': case 'm': case 'L': case 'l': case 'H': case 'h': case 'V': case 'v':
    case 'C': case 'c': case 'S': case 's': case 'A': case 'a': case 'Z': case 'z':
      return true;
    default:
      return false;
  }

}

// Reads a number in the C locale, strtod() can't be used, since Qt sets the locale of the user, where the decimal separator can be a comma.
bool ReadNumber(const char **data, qreal *value) {

  SkipSeparators(data);
  const char *p = *data;

  qreal sign = 1.0;
  if (*p == '+' || *p == '-') {
    if (*p == '-') sign = -1.0;
    ++p;
  }

  qreal number = 0.0;
  bool has_digits = false;
  while (*p >= '0' && *p <= '9') {
    number = number * 10.0 + static_cast<qreal>(*p - '0');
    has_digits = true;
    ++p;
  }
  if (*p == '.') {
    ++p;
    qreal scale = 0.1;
    while (*p >= '0' && *p <= '9') {
      number += static_cast<qreal>(*p - '0') * scale;
      scale *= 0.1;
      has_digits = true;
      ++p;
    }
  }

  if (!has_digits) return false;

  *value = sign * number;
  *data = p;
  return true;

}

bool ReadPoint(const char **data, QPointF *point) {

  qreal x = 0.0;
  qreal y = 0.0;
  if (!ReadNumber(data, &x) || !ReadNumber(data, &y)) return false;
  *point = QPointF(x, y);
  return true;

}

// Adds an SVG elliptical arc without x axis rotation, the icons don't rotate their arcs.
// See https://www.w3.org/TR/SVG/implnote.html#ArcConversionEndpointToCenter
void ArcTo(QPainterPath *path, const QPointF &start, qreal rx, qreal ry, const bool large_arc, const bool sweep, const QPointF &end) {

  if (start == end) return;

  rx = std::abs(rx);
  ry = std::abs(ry);
  if (rx <= 0.0 || ry <= 0.0) {
    path->lineTo(end);
    return;
  }

  const qreal x1 = (start.x() - end.x()) / 2.0;
  const qreal y1 = (start.y() - end.y()) / 2.0;

  // The radii are scaled up when they're too small to reach the end point.
  const qreal lambda = (x1 * x1) / (rx * rx) + (y1 * y1) / (ry * ry);
  if (lambda > 1.0) {
    const qreal radius_scale = std::sqrt(lambda);
    rx *= radius_scale;
    ry *= radius_scale;
  }

  const qreal numerator = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
  const qreal denominator = rx * rx * y1 * y1 + ry * ry * x1 * x1;
  qreal coefficient = denominator > 0.0 ? std::sqrt(std::max(0.0, numerator / denominator)) : 0.0;
  if (large_arc == sweep) coefficient = -coefficient;
  const qreal center_x1 = coefficient * rx * y1 / ry;
  const qreal center_y1 = -coefficient * ry * x1 / rx;
  const QPointF center(center_x1 + (start.x() + end.x()) / 2.0, center_y1 + (start.y() + end.y()) / 2.0);

  const qreal start_angle = std::atan2((y1 - center_y1) / ry, (x1 - center_x1) / rx);
  qreal sweep_angle = std::atan2((-y1 - center_y1) / ry, (-x1 - center_x1) / rx) - start_angle;
  if (sweep && sweep_angle < 0.0) {
    sweep_angle += 2.0 * kPi;
  }
  else if (!sweep && sweep_angle > 0.0) {
    sweep_angle -= 2.0 * kPi;
  }

  // Qt measures angles counter-clockwise on the screen, while the SVG angles go clockwise, since the y axis points down.
  path->arcTo(QRectF(center.x() - rx, center.y() - ry, 2.0 * rx, 2.0 * ry), -qRadiansToDegrees(start_angle), -qRadiansToDegrees(sweep_angle));

}

// Appends SVG path data to the path, the M, L, H, V, C, S, A and Z commands are supported.
void AppendSvgPath(QPainterPath *path, const char *data) {

  QPointF current;
  QPointF subpath_start;
  QPointF last_control;
  char command = 0;
  char previous_command = 0;

  while (true) {
    SkipSeparators(&data);
    if (*data == '\0') break;

    if (IsCommand(*data)) {
      command = *data;
      ++data;
    }
    else if (command == 0 || command == 'Z' || command == 'z') {
      // A number without a command before it, the path data is invalid.
      return;
    }
    else if (command == 'M') {
      // More coordinate pairs after a move are lines.
      command = 'L';
    }
    else if (command == 'm') {
      command = 'l';
    }

    const bool relative = command >= 'a' && command <= 'z';
    const char absolute_command = relative ? static_cast<char>(command - ('a' - 'A')) : command;
    const QPointF origin = relative ? current : QPointF();

    switch (absolute_command) {
      case 'M':{
        QPointF point;
        if (!ReadPoint(&data, &point)) return;
        point += origin;
        path->moveTo(point);
        current = point;
        subpath_start = point;
        break;
      }
      case 'L':{
        QPointF point;
        if (!ReadPoint(&data, &point)) return;
        point += origin;
        path->lineTo(point);
        current = point;
        break;
      }
      case 'H':{
        qreal x = 0.0;
        if (!ReadNumber(&data, &x)) return;
        current.setX(relative ? current.x() + x : x);
        path->lineTo(current);
        break;
      }
      case 'V':{
        qreal y = 0.0;
        if (!ReadNumber(&data, &y)) return;
        current.setY(relative ? current.y() + y : y);
        path->lineTo(current);
        break;
      }
      case 'C':{
        QPointF control1;
        QPointF control2;
        QPointF point;
        if (!ReadPoint(&data, &control1) || !ReadPoint(&data, &control2) || !ReadPoint(&data, &point)) return;
        path->cubicTo(control1 + origin, control2 + origin, point + origin);
        last_control = control2 + origin;
        current = point + origin;
        break;
      }
      case 'S':{
        QPointF control2;
        QPointF point;
        if (!ReadPoint(&data, &control2) || !ReadPoint(&data, &point)) return;
        // The first control point is the reflection of the last one, when the previous command was a curve too.
        const bool previous_was_curve = previous_command == 'C' || previous_command == 'c' || previous_command == 'S' || previous_command == 's';
        const QPointF control1 = previous_was_curve ? current * 2.0 - last_control : current;
        path->cubicTo(control1, control2 + origin, point + origin);
        last_control = control2 + origin;
        current = point + origin;
        break;
      }
      case 'A':{
        qreal rx = 0.0;
        qreal ry = 0.0;
        qreal rotation = 0.0;
        qreal large_arc = 0.0;
        qreal sweep = 0.0;
        QPointF point;
        if (!ReadNumber(&data, &rx) || !ReadNumber(&data, &ry) || !ReadNumber(&data, &rotation) || !ReadNumber(&data, &large_arc) || !ReadNumber(&data, &sweep) || !ReadPoint(&data, &point)) return;
        point += origin;
        ArcTo(path, current, rx, ry, large_arc > 0.5, sweep > 0.5, point);
        current = point;
        break;
      }
      case 'Z':{
        path->closeSubpath();
        current = subpath_start;
        break;
      }
      default:
        return;
    }

    previous_command = command;
  }

}

const QHash<QString, IconPaths> &Icons() {

  static const QHash<QString, IconPaths> icons = []() {
    QHash<QString, IconPaths> result;
    for (const IconData &icon_data : kIcons) {
      IconPaths icon_paths;
      if (icon_data.stroke) AppendSvgPath(&icon_paths.stroke, icon_data.stroke);
      if (icon_data.fill) AppendSvgPath(&icon_paths.fill, icon_data.fill);
      result.insert(QString::fromLatin1(icon_data.name), icon_paths);
    }
    return result;
  }();

  return icons;

}

QColor IconColor(const QIcon::Mode mode, const QIcon::State state, const SymbolicIconEngine::Style style) {

  const QPalette palette = QGuiApplication::palette();
  switch (mode) {
    case QIcon::Disabled:
      return palette.color(QPalette::Disabled, QPalette::WindowText);
    case QIcon::Selected:
      return palette.color(QPalette::Active, QPalette::HighlightedText);
    case QIcon::Normal:
    case QIcon::Active:
      break;
  }

  if (style != SymbolicIconEngine::Style::Normal) {
    const ThemeTokens tokens = ThemeTokens::FromPalette(palette, Appearance::AccentColor());
    if (style == SymbolicIconEngine::Style::Accent) return tokens.accent_text;
    return state == QIcon::On ? tokens.accent_text : tokens.text_muted;
  }

  return palette.color(QPalette::Active, QPalette::WindowText);

}

}  // namespace

SymbolicIconEngine::SymbolicIconEngine(const QString &name, const Style style) : name_(name), style_(style) {}

QIcon SymbolicIconEngine::Icon(const QString &name, const Style style) {

  return QIcon(new SymbolicIconEngine(name, style));

}

QStringList SymbolicIconEngine::IconNames() {

  QStringList names;
  for (const IconData &icon_data : kIcons) {
    names << QString::fromLatin1(icon_data.name);
  }
  return names;

}

bool SymbolicIconEngine::HasIcon(const QString &name) {

  return Icons().contains(name);

}

void SymbolicIconEngine::Draw(QPainter *painter, const QString &name, const QRectF &rect, const QColor &color) {

  const QHash<QString, IconPaths> &icons = Icons();
  const QHash<QString, IconPaths>::const_iterator it = icons.constFind(name);
  if (it == icons.constEnd() || rect.isEmpty()) return;

  painter->save();
  painter->setRenderHint(QPainter::Antialiasing);
  painter->translate(rect.topLeft());
  painter->scale(rect.width() / kGridSize, rect.height() / kGridSize);
  if (!it->fill.isEmpty()) {
    painter->fillPath(it->fill, color);
  }
  if (!it->stroke.isEmpty()) {
    painter->strokePath(it->stroke, QPen(color, kStrokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  }
  painter->restore();

}

void SymbolicIconEngine::paint(QPainter *painter, const QRect &rect, const QIcon::Mode mode, const QIcon::State state) {

  Draw(painter, name_, QRectF(rect), IconColor(mode, state, style_));

}

QSize SymbolicIconEngine::actualSize(const QSize &size, const QIcon::Mode mode, const QIcon::State state) {

  Q_UNUSED(mode)
  Q_UNUSED(state)

  // The icons are scalable, so any size is available.
  return size;

}

QPixmap SymbolicIconEngine::pixmap(const QSize &size, const QIcon::Mode mode, const QIcon::State state) {

  return scaledPixmap(size, mode, state, 1.0);

}

QPixmap SymbolicIconEngine::scaledPixmap(const QSize &size, const QIcon::Mode mode, const QIcon::State state, const qreal scale) {

  const QSize pixel_size = (QSizeF(size) * scale).toSize();
  if (pixel_size.isEmpty()) return QPixmap();

  QPixmap icon_pixmap(pixel_size);
  icon_pixmap.fill(Qt::transparent);
  icon_pixmap.setDevicePixelRatio(scale);

  QPainter painter(&icon_pixmap);
  Draw(&painter, name_, QRectF(QPointF(0.0, 0.0), QSizeF(size)), IconColor(mode, state, style_));
  painter.end();

  return icon_pixmap;

}

QString SymbolicIconEngine::key() const {

  return u"SymbolicIconEngine"_s;

}

QIconEngine *SymbolicIconEngine::clone() const {

  return new SymbolicIconEngine(name_, style_);

}

QString SymbolicIconEngine::iconName() {

  return name_;

}

bool SymbolicIconEngine::isNull() {

  return !HasIcon(name_);

}
