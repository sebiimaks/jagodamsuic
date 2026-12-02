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

#include <QtGlobal>
#include <QApplication>
#include <QGuiApplication>
#include <QStyleHints>
#include <QStyle>
#include <QObject>
#include <QThread>
#include <QList>
#include <QMap>
#include <QPalette>
#include <QColor>

#include "settings.h"
#include "appearance.h"
#include "themetokens.h"
#include "utilities/colorutils.h"
#include "utilities/styleutils.h"
#include "constants/appearancesettings.h"

namespace {

bool DarkModeSetting() {

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  const bool dark_mode = s.value(AppearanceSettings::kDarkMode, AppearanceSettings::kDefaultDarkMode).toBool();
  s.endGroup();

  return dark_mode;

}

}  // namespace

Appearance::Appearance(QObject *parent) : QObject(parent), system_palette_(QApplication::palette()) {

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  // The warm color set follows the system when it switches between light and dark.
  QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this]() {
    if (CurrentColorPreset() == AppearanceSettings::ColorPreset::Warm && StyleSupportsCustomColors()) {
      ApplyWarmColors(DarkModeSetting());
    }
  });
#endif

}

namespace {

bool IsTextColorRole(const QPalette::ColorRole color_role) {

  return color_role == QPalette::WindowText || color_role == QPalette::Text || color_role == QPalette::ButtonText || color_role == QPalette::BrightText || color_role == QPalette::PlaceholderText;

}

QPalette::ColorRole BackgroundRoleForTextRole(const QPalette::ColorRole color_role) {

  switch (color_role) {
    case QPalette::Text:
    case QPalette::PlaceholderText:
      return QPalette::Base;
    case QPalette::ButtonText:
      return QPalette::Button;
    default:
      return QPalette::Window;
  }

}

QColor DimmedTextColor(const QColor &text_color, const QColor &background_color) {

  return QColor((text_color.red() + background_color.red()) / 2, (text_color.green() + background_color.green()) / 2, (text_color.blue() + background_color.blue()) / 2);

}

}  // namespace

const QList<Appearance::ColorRole> &Appearance::ColorRoles() {

  static const QList<ColorRole> color_roles = {
    { QPalette::Window, QLatin1String(AppearanceSettings::kColorWindow) },
    { QPalette::WindowText, QLatin1String(AppearanceSettings::kColorWindowText) },
    { QPalette::Base, QLatin1String(AppearanceSettings::kColorBase) },
    { QPalette::AlternateBase, QLatin1String(AppearanceSettings::kColorAlternateBase) },
    { QPalette::Text, QLatin1String(AppearanceSettings::kColorText) },
    { QPalette::Button, QLatin1String(AppearanceSettings::kColorButton) },
    { QPalette::ButtonText, QLatin1String(AppearanceSettings::kColorButtonText) },
    { QPalette::BrightText, QLatin1String(AppearanceSettings::kColorBrightText) },
    { QPalette::PlaceholderText, QLatin1String(AppearanceSettings::kColorPlaceholderText) },
    { QPalette::ToolTipBase, QLatin1String(AppearanceSettings::kColorToolTipBase) },
    { QPalette::ToolTipText, QLatin1String(AppearanceSettings::kColorToolTipText) }
  };

  return color_roles;

}

const QMap<QPalette::ColorRole, QColor> &Appearance::DarkColors() {

  static const QMap<QPalette::ColorRole, QColor> dark_colors = {
    { QPalette::Window, QColor(53, 53, 53) },
    { QPalette::WindowText, QColor(240, 240, 240) },
    { QPalette::Base, QColor(35, 35, 35) },
    { QPalette::AlternateBase, QColor(53, 53, 53) },
    { QPalette::Text, QColor(240, 240, 240) },
    { QPalette::Button, QColor(53, 53, 53) },
    { QPalette::ButtonText, QColor(240, 240, 240) },
    { QPalette::BrightText, QColor(255, 80, 80) },
    { QPalette::PlaceholderText, QColor(140, 140, 140) },
    { QPalette::ToolTipBase, QColor(53, 53, 53) },
    { QPalette::ToolTipText, QColor(240, 240, 240) }
  };

  return dark_colors;

}

const QMap<QPalette::ColorRole, QColor> &Appearance::WarmLightColors() {

  static const QMap<QPalette::ColorRole, QColor> warm_light_colors = {
    { QPalette::Window, QColor(0xF2, 0xF0, 0xEB) },
    { QPalette::WindowText, QColor(0x1C, 0x1A, 0x17) },
    { QPalette::Base, QColor(0xFF, 0xFF, 0xFF) },
    { QPalette::AlternateBase, QColor(0xF8, 0xF7, 0xF4) },
    { QPalette::Text, QColor(0x1C, 0x1A, 0x17) },
    { QPalette::Button, QColor(0xEC, 0xE9, 0xE3) },
    { QPalette::ButtonText, QColor(0x1C, 0x1A, 0x17) },
    { QPalette::BrightText, QColor(0xFF, 0xFF, 0xFF) },
    { QPalette::PlaceholderText, QColor(0x68, 0x63, 0x5B) },
    { QPalette::ToolTipBase, QColor(0x1C, 0x1A, 0x17) },
    { QPalette::ToolTipText, QColor(0xF5, 0xF3, 0xEF) },
    { QPalette::Light, QColor(0xFF, 0xFF, 0xFF) },
    { QPalette::Midlight, QColor(0xF8, 0xF7, 0xF4) },
    { QPalette::Mid, QColor(0xDA, 0xD5, 0xCC) },
    { QPalette::Dark, QColor(0xB8, 0xB2, 0xA7) },
    { QPalette::Shadow, QColor(0x8C, 0x85, 0x79) },
    { QPalette::LinkVisited, QColor(0x7A, 0x4E, 0x8C) }
  };

  return warm_light_colors;

}

const QMap<QPalette::ColorRole, QColor> &Appearance::WarmDarkColors() {

  static const QMap<QPalette::ColorRole, QColor> warm_dark_colors = {
    { QPalette::Window, QColor(0x12, 0x11, 0x10) },
    { QPalette::WindowText, QColor(0xF5, 0xF3, 0xEF) },
    { QPalette::Base, QColor(0x16, 0x15, 0x13) },
    { QPalette::AlternateBase, QColor(0x1B, 0x1A, 0x18) },
    { QPalette::Text, QColor(0xF5, 0xF3, 0xEF) },
    { QPalette::Button, QColor(0x26, 0x24, 0x20) },
    { QPalette::ButtonText, QColor(0xF5, 0xF3, 0xEF) },
    { QPalette::BrightText, QColor(0xFF, 0xFF, 0xFF) },
    { QPalette::PlaceholderText, QColor(0x94, 0x8F, 0x86) },
    { QPalette::ToolTipBase, QColor(0xF5, 0xF3, 0xEF) },
    { QPalette::ToolTipText, QColor(0x1C, 0x1A, 0x17) },
    { QPalette::Light, QColor(0x3C, 0x39, 0x34) },
    { QPalette::Midlight, QColor(0x2D, 0x2B, 0x27) },
    { QPalette::Mid, QColor(0x3C, 0x39, 0x34) },
    { QPalette::Dark, QColor(0x0B, 0x0A, 0x09) },
    { QPalette::Shadow, QColor(0x00, 0x00, 0x00) },
    { QPalette::LinkVisited, QColor(0xC4, 0xA7, 0xE7) }
  };

  return warm_dark_colors;

}

AppearanceSettings::ColorPreset Appearance::ColorPresetFromSettings(Settings &s) {

  if (!s.contains(QLatin1String(AppearanceSettings::kColorPreset))) {
    return s.value(AppearanceSettings::kUseCustomColorSet, AppearanceSettings::kDefaultUseCustomColorSet).toBool() ? AppearanceSettings::ColorPreset::Custom : AppearanceSettings::kDefaultColorPreset;
  }

  switch (s.value(AppearanceSettings::kColorPreset).toInt()) {
    case static_cast<int>(AppearanceSettings::ColorPreset::System):
      return AppearanceSettings::ColorPreset::System;
    case static_cast<int>(AppearanceSettings::ColorPreset::Warm):
      return AppearanceSettings::ColorPreset::Warm;
    case static_cast<int>(AppearanceSettings::ColorPreset::Custom):
      return AppearanceSettings::ColorPreset::Custom;
    default:
      return AppearanceSettings::kDefaultColorPreset;
  }

}

AppearanceSettings::ColorPreset Appearance::CurrentColorPreset() {

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  const AppearanceSettings::ColorPreset color_preset = ColorPresetFromSettings(s);
  s.endGroup();

  return color_preset;

}

namespace {

QColor &CachedAccentColor() {

  static QColor accent_color;
  return accent_color;

}

QColor AccentColorFromSettings() {

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  const QColor accent_color = s.value(AppearanceSettings::kAccentColor).value<QColor>();
  s.endGroup();

  return accent_color.isValid() ? accent_color : Appearance::DefaultAccentColor();

}

}  // namespace

QColor Appearance::DefaultAccentColor() {

  return QColor(static_cast<QRgb>(AppearanceSettings::kDefaultAccentColor));

}

QColor Appearance::AccentColor() {

  QColor &accent_color = CachedAccentColor();
  if (!accent_color.isValid()) {
    accent_color = AccentColorFromSettings();
  }

  return accent_color;

}

void Appearance::ReloadAccentColor() {

  CachedAccentColor() = AccentColorFromSettings();

}

bool Appearance::StyleSupportsCustomColors() {

  return QApplication::style() && Utilities::StyleHasCustomPaletteColorsSupport(QApplication::style()->name());

}

bool Appearance::UseDarkColors(const bool dark_mode) const {

  if (dark_mode) return true;

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  const Qt::ColorScheme color_scheme = QGuiApplication::styleHints()->colorScheme();
  if (color_scheme != Qt::ColorScheme::Unknown) {
    return color_scheme == Qt::ColorScheme::Dark;
  }
#endif

  // Qt before 6.5, as in Debian bookworm, can't tell the color scheme, so use the palette of the system from before any colors were applied.
  return Utilities::IsPaletteDark(system_palette_);

}

void Appearance::ApplyWarmColors(const bool dark_mode) const {

  const bool use_dark_colors = UseDarkColors(dark_mode);
  QMap<QPalette::ColorRole, QColor> colors = use_dark_colors ? WarmDarkColors() : WarmLightColors();

  // The highlight is the accent, so the selection in text fields, focus frames and progress bars match the rest of the window.
  const QColor accent_color = AccentColor();
  colors.insert(QPalette::Highlight, accent_color);
  colors.insert(QPalette::HighlightedText, ThemeTokens::ForegroundOn(accent_color));
  colors.insert(QPalette::Link, ThemeTokens::Mix(accent_color, use_dark_colors ? QColor(Qt::white) : QColor(Qt::black), use_dark_colors ? 0.45F : 0.14F));

  SetCustomPaletteColors(colors);

}

void Appearance::LoadCustomPaletteColors() {

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  const AppearanceSettings::ColorPreset color_preset = ColorPresetFromSettings(s);

  if (color_preset == AppearanceSettings::ColorPreset::Custom) {
    QMap<QPalette::ColorRole, QColor> colors;
    for (const ColorRole &color_role : ColorRoles()) {
      const QVariant value = s.value(color_role.settings_key);
      if (value.isValid()) {
        const QColor color = value.value<QColor>();
        if (color.isValid()) {
          colors.insert(color_role.role, color);
        }
      }
    }
    SetCustomPaletteColors(colors);
  }

  s.endGroup();

  if (color_preset == AppearanceSettings::ColorPreset::Warm && StyleSupportsCustomColors()) {
    ApplyWarmColors(DarkModeSetting());
  }

}

void Appearance::SetCustomPaletteColors(const QMap<QPalette::ColorRole, QColor> &colors) {

  Q_ASSERT(QThread::currentThread() == qApp->thread());

  // Only set the active and inactive color groups here, the disabled color group is handled below so that disabled widgets still look greyed out with a custom color set.
  QPalette palette = QApplication::palette();
  for (QMap<QPalette::ColorRole, QColor>::const_iterator it = colors.constBegin(); it != colors.constEnd(); ++it) {
    if (it.value().isValid()) {
      palette.setColor(QPalette::Active, it.key(), it.value());
      palette.setColor(QPalette::Inactive, it.key(), it.value());
      if (!IsTextColorRole(it.key())) {
        palette.setColor(QPalette::Disabled, it.key(), it.value());
      }
    }
  }

  // Dim the text roles for the disabled color group by blending them with the corresponding background color.
  for (QMap<QPalette::ColorRole, QColor>::const_iterator it = colors.constBegin(); it != colors.constEnd(); ++it) {
    if (it.value().isValid() && IsTextColorRole(it.key())) {
      const QColor background_color = palette.color(QPalette::Disabled, BackgroundRoleForTextRole(it.key()));
      palette.setColor(QPalette::Disabled, it.key(), DimmedTextColor(it.value(), background_color));
    }
  }

  QApplication::setPalette(palette);

}
