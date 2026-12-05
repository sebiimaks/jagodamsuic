/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2012, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <utility>

#include <QApplication>
#include <QGuiApplication>
#include <QWidget>
#include <QStyleFactory>
#include <QStyleHints>
#include <QVariant>
#include <QMap>
#include <QString>
#include <QColor>
#include <QPalette>
#include <QColorDialog>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QPointer>
#include <QRadioButton>
#include <QSlider>
#include <QBoxLayout>
#include <QFormLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QMainWindow>
#include <QMenuBar>
#include <QSettings>

#include "appearancesettingspage.h"
#include "constants/appearancesettings.h"
#include "constants/mainwindowsettings.h"
#include "constants/filefilterconstants.h"
#include "utilities/styleutils.h"
#include "core/iconloader.h"
#include "core/stylehelper.h"
#include "core/settings.h"
#include "core/appearance.h"
#include "settingspage.h"
#include "settingsdialog.h"
#include "ui_appearancesettingspage.h"

using namespace Qt::Literals::StringLiterals;
using namespace AppearanceSettings;

namespace {

// Like at startup, styles with a dark mode of their own get the dark color scheme for dark mode.
// Otherwise the color scheme is left to the system: the warm color set has its own dark colors for dark mode, and follows the color scheme of the system without it, so a dark color scheme set for another style must not stay.
void SetColorScheme(const QString &style_name, const bool dark_mode) {

#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
  QGuiApplication::styleHints()->setColorScheme(Utilities::StyleHasDarkModeSupport(style_name) && dark_mode ? Qt::ColorScheme::Dark : Qt::ColorScheme::Unknown);
#else
  Q_UNUSED(style_name)
  Q_UNUSED(dark_mode)
#endif

}

}  // namespace

AppearanceSettingsPage::AppearanceSettingsPage(SettingsDialog *dialog, SharedPtr<Appearance> appearance, QWidget *parent)
    : SettingsPage(dialog, parent),
      ui_(new Ui_AppearanceSettingsPage),
      appearance_(appearance),
      original_style_(QApplication::style() ? QApplication::style()->objectName() : QString()),
      system_palette_(appearance ? appearance->system_palette() : QApplication::palette()),
      original_dark_mode_(false),
      original_color_preset_(AppearanceSettings::ColorPreset::System),
      background_image_type_(BackgroundImageType::Default) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"view-media-visualization"_s, true, 0, 32));

  ui_->combobox_style->addItem(u"default"_s, u"default"_s);
  const QStringList styles = QStyleFactory::keys();
  for (const QString &style : styles) {
    ui_->combobox_style->addItem(style, style);
  }

  CreateColorSelectors();

  ui_->combobox_background_image_position->setItemData(0, static_cast<int>(BackgroundImagePosition::UpperLeft));
  ui_->combobox_background_image_position->setItemData(1, static_cast<int>(BackgroundImagePosition::UpperRight));
  ui_->combobox_background_image_position->setItemData(2, static_cast<int>(BackgroundImagePosition::Middle));
  ui_->combobox_background_image_position->setItemData(3, static_cast<int>(BackgroundImagePosition::BottomLeft));
  ui_->combobox_background_image_position->setItemData(4, static_cast<int>(BackgroundImagePosition::BottomRight));

  ui_->combobox_row_density->setItemData(0, static_cast<int>(RowDensity::Compact));
  ui_->combobox_row_density->setItemData(1, static_cast<int>(RowDensity::Regular));
  ui_->combobox_row_density->setItemData(2, static_cast<int>(RowDensity::Comfortable));

  QObject::connect(ui_->checkbox_dark_mode, &QCheckBox::toggled, this, &AppearanceSettingsPage::DarkModeToggled);

  QObject::connect(ui_->use_warm_color_set, &QRadioButton::toggled, this, &AppearanceSettingsPage::UseCustomColorSetOptionChanged);
  QObject::connect(ui_->use_system_color_set, &QRadioButton::toggled, this, &AppearanceSettingsPage::UseCustomColorSetOptionChanged);
  QObject::connect(ui_->use_custom_color_set, &QRadioButton::toggled, this, &AppearanceSettingsPage::UseCustomColorSetOptionChanged);
  QObject::connect(ui_->use_custom_color_set, &QRadioButton::toggled, ui_->widget_custom_colors, &QWidget::setEnabled);
  QObject::connect(ui_->button_dark_colors, &QPushButton::pressed, this, &AppearanceSettingsPage::SetDarkColors);
  QObject::connect(ui_->button_reset_colors, &QPushButton::pressed, this, &AppearanceSettingsPage::ResetToDefaultColors);

  QObject::connect(ui_->select_accent_color, &QPushButton::pressed, this, &AppearanceSettingsPage::SelectAccentColor);
  QObject::connect(ui_->button_reset_accent_color, &QPushButton::pressed, this, &AppearanceSettingsPage::ResetAccentColor);

  QObject::connect(ui_->select_playlist_playing_song_color, &QPushButton::pressed, this, &AppearanceSettingsPage::PlaylistPlayingSongSelectColor);
  QObject::connect(ui_->playlist_playing_song_color_system, &QRadioButton::toggled, this, &AppearanceSettingsPage::PlaylistPlayingSongColorSystem);

  QObject::connect(ui_->use_default_background, &QRadioButton::toggled, this, &AppearanceSettingsPage::UpdateBackgroundImageControls);
  QObject::connect(ui_->use_no_background, &QRadioButton::toggled, this, &AppearanceSettingsPage::UpdateBackgroundImageControls);
  QObject::connect(ui_->use_album_cover_background, &QRadioButton::toggled, this, &AppearanceSettingsPage::UpdateBackgroundImageControls);
  QObject::connect(ui_->use_strawbs_background, &QRadioButton::toggled, this, &AppearanceSettingsPage::UpdateBackgroundImageControls);
  QObject::connect(ui_->use_custom_background_image, &QRadioButton::toggled, this, &AppearanceSettingsPage::UpdateBackgroundImageControls);
  QObject::connect(ui_->checkbox_background_image_album_cover_when_playing, &QCheckBox::toggled, this, &AppearanceSettingsPage::UpdateBackgroundImageControls);

  QObject::connect(ui_->select_background_image_filename_button, &QPushButton::pressed, this, &AppearanceSettingsPage::SelectBackgroundImage);
  QObject::connect(ui_->use_custom_background_image, &QRadioButton::toggled, ui_->background_image_filename, &AppearanceSettingsPage::setEnabled);
  QObject::connect(ui_->use_custom_background_image, &QRadioButton::toggled, ui_->select_background_image_filename_button, &AppearanceSettingsPage::setEnabled);

  QObject::connect(ui_->checkbox_background_image_stretch, &QCheckBox::toggled, ui_->checkbox_background_image_do_not_cut, &AppearanceSettingsPage::setEnabled);
  QObject::connect(ui_->checkbox_background_image_stretch, &QCheckBox::toggled, ui_->checkbox_background_image_keep_aspect_ratio, &AppearanceSettingsPage::setEnabled);
  QObject::connect(ui_->checkbox_background_image_stretch, &QCheckBox::toggled, ui_->spinbox_background_image_maxsize, &AppearanceSettingsPage::setDisabled);

  QObject::connect(ui_->checkbox_background_image_keep_aspect_ratio, &QCheckBox::toggled, ui_->checkbox_background_image_do_not_cut, &AppearanceSettingsPage::setEnabled);

  QObject::connect(ui_->slider_background_image_blur, &QSlider::valueChanged, this, &AppearanceSettingsPage::BackgroundImageBlurLevelChanged);
  QObject::connect(ui_->slider_background_image_opacity, &QSlider::valueChanged, this, &AppearanceSettingsPage::BackgroundImageOpacityLevelChanged);

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN32)
  ui_->checkbox_system_icons->setEnabled(false);
#else
  ui_->checkbox_system_icons->setEnabled(true);
#endif

  AppearanceSettingsPage::Load();

}

AppearanceSettingsPage::~AppearanceSettingsPage() = default;

void AppearanceSettingsPage::Load() {

  // Disconnect while loading so intermediate combobox signals don't trigger StyleChanged before colors are ready.
  QObject::disconnect(ui_->combobox_style, &QComboBox::currentIndexChanged, this, &AppearanceSettingsPage::StyleChanged);

  Settings s;
  s.beginGroup(kSettingsGroup);

  // Style
  original_style_ = QApplication::style() ? QApplication::style()->objectName() : QString();
  ComboBoxLoadFromSettings(s, ui_->combobox_style, QLatin1String(kStyle), u"default"_s);

#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN32)
  ui_->checkbox_system_icons->setChecked(s.value(kSystemThemeIcons, kDefaultSystemIcons).toBool());
#endif

  original_dark_mode_ = s.value(kDarkMode, kDefaultDarkMode).toBool();
  ui_->checkbox_dark_mode->setChecked(original_dark_mode_);

  // Colors
  const QPalette palette = QApplication::palette();

  // Keep in mind originals colors, in case the user clicks on Cancel, to be able to restore colors
  original_color_preset_ = Appearance::ColorPresetFromSettings(s);
  const bool use_custom_color_set = original_color_preset_ == ColorPreset::Custom;

  current_colors_.clear();
  for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
    const QVariant value = s.value(color_role.settings_key);
    QColor color = value.isValid() ? value.value<QColor>() : QColor();
    if (!color.isValid()) {
      color = palette.color(color_role.role);
    }
    current_colors_.insert(color_role.role, color);
  }

  original_colors_ = current_colors_;

  UpdateColorSelectorsColors();

  // Layout
  current_accent_color_ = Appearance::AccentColor();
  UpdateColorSelectorColor(ui_->select_accent_color, current_accent_color_);

  int row_density_index = ui_->combobox_row_density->findData(s.value(kRowDensity, static_cast<int>(kDefaultRowDensity)).toInt());
  if (row_density_index < 0) {
    row_density_index = ui_->combobox_row_density->findData(static_cast<int>(kDefaultRowDensity));
  }
  ui_->combobox_row_density->setCurrentIndex(row_density_index);

  ui_->checkbox_show_format_badge->setChecked(s.value(kShowFormatBadge, kDefaultShowFormatBadge).toBool());
  ui_->checkbox_show_analyzer->setChecked(s.value(kShowAnalyzer, kDefaultShowAnalyzer).toBool());

  {
    Settings mainwindow_settings;
    mainwindow_settings.beginGroup(MainWindowSettings::kSettingsGroup);
    ui_->checkbox_show_menu_bar->setChecked(mainwindow_settings.value(MainWindowSettings::kShowMenuBar, MainWindowSettings::kDefaultShowMenuBar).toBool());
    mainwindow_settings.endGroup();
  }
  ui_->checkbox_show_menu_bar->setVisible(!MenuBarIsNative());

  // Currently playing song color
  current_playlist_playing_song_color_ = s.value(kPlaylistPlayingSongColor).value<QColor>();
  if (current_playlist_playing_song_color_.isValid()) {
    ui_->playlist_playing_song_color_custom->setChecked(true);
  }
  else {
    ui_->playlist_playing_song_color_system->setChecked(true);
    current_playlist_playing_song_color_ = StyleHelper::highlightColor();
  }
  UpdateColorSelectorColor(ui_->select_playlist_playing_song_color, current_playlist_playing_song_color_);
  PlaylistPlayingSongColorSystem(ui_->playlist_playing_song_color_system->isChecked());

  // Playlist background image
  {
    const int v = s.value(kBackgroundImageType, static_cast<int>(kDefaultBackgroundImageType)).toInt();
    background_image_type_ = (v >= static_cast<int>(BackgroundImageType::Default) && v <= static_cast<int>(BackgroundImageType::Strawbs)) ? static_cast<BackgroundImageType>(v) : kDefaultBackgroundImageType;
  }
  background_image_filename_ = s.value(kBackgroundImageFilename).toString();

  switch (original_color_preset_) {
    case ColorPreset::Warm:
      ui_->use_warm_color_set->setChecked(true);
      break;
    case ColorPreset::Custom:
      ui_->use_custom_color_set->setChecked(true);
      break;
    case ColorPreset::System:
      ui_->use_system_color_set->setChecked(true);
      break;
  }
  ui_->widget_custom_colors->setEnabled(use_custom_color_set);

  switch (background_image_type_) {
    case BackgroundImageType::Default:
      ui_->use_default_background->setChecked(true);
      break;
    case BackgroundImageType::None:
      ui_->use_no_background->setChecked(true);
      break;
    case BackgroundImageType::Custom:
      ui_->use_custom_background_image->setChecked(true);
      break;
    case BackgroundImageType::Album:
      ui_->use_album_cover_background->setChecked(true);
      break;
    case BackgroundImageType::Strawbs:
      ui_->use_strawbs_background->setChecked(true);
      break;
  }
  ui_->background_image_filename->setText(background_image_filename_);
  ui_->checkbox_background_image_album_cover_when_playing->setChecked(s.value(kBackgroundImageAlbumCoverWhenPlaying, kDefaultBackgroundImageAlbumCoverWhenPlaying).toBool());
  UpdateBackgroundImageControls();

  const int background_image_position = s.value(kBackgroundImagePosition, static_cast<int>(kDefaultBackgroundImagePosition)).toInt();
  int background_image_position_index = ui_->combobox_background_image_position->findData(background_image_position);
  if (background_image_position_index < 0) {
    background_image_position_index = ui_->combobox_background_image_position->findData(static_cast<int>(kDefaultBackgroundImagePosition));
  }
  ui_->combobox_background_image_position->setCurrentIndex(background_image_position_index);

  ui_->spinbox_background_image_maxsize->setValue(s.value(kBackgroundImageMaxSize, kDefaultBackgroundImageMaxSize).toInt());
  ui_->checkbox_background_image_stretch->setChecked(s.value(kBackgroundImageStretch, kDefaultBackgroundImageStretch).toBool());
  ui_->checkbox_background_image_do_not_cut->setChecked(s.value(kBackgroundImageDoNotCut, kDefaultBackgroundImageDoNotCut).toBool());
  ui_->checkbox_background_image_keep_aspect_ratio->setChecked(s.value(kBackgroundImageKeepAspectRatio, kDefaultBackgroundImageKeepAspectRatio).toBool());
  ui_->slider_background_image_blur->setValue(s.value(kBackgroundImageBlurRadius, kDefaultBackgroundImageBlurRadius).toInt());
  ui_->slider_background_image_opacity->setValue(s.value(kBackgroundImageOpacityLevel, kDefaultBackgroundImageOpacityLevel).toInt());

  ui_->checkbox_background_image_keep_aspect_ratio->setEnabled(ui_->checkbox_background_image_stretch->isChecked());
  ui_->checkbox_background_image_do_not_cut->setEnabled(ui_->checkbox_background_image_stretch->isChecked() && ui_->checkbox_background_image_keep_aspect_ratio->isChecked());

  // Button sizes
  ui_->spinbox_icon_size_play_control_buttons->setValue(s.value(kIconSizePlayControlButtons, kDefaultIconSizePlayControlButtons).toInt());
  ui_->spinbox_icon_size_playlist_buttons->setValue(s.value(kIconSizePlaylistButtons, kDefaultIconSizePlaylistButtons).toInt());
  ui_->spinbox_icon_size_left_panel_buttons->setValue(s.value(kIconSizeLeftPanelButtons, kDefaultIconSizeLeftPanelButtons).toInt());
  ui_->spinbox_icon_size_configure_buttons->setValue(s.value(kIconSizeConfigureButtons, kDefaultIconSizeConfigureButtons).toInt());

  original_background_image_filename_ = background_image_filename_;
  original_playlist_playing_song_color_ = current_playlist_playing_song_color_;

  s.endGroup();

  Init(ui_->layout_appearancesettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

  QObject::connect(ui_->combobox_style, &QComboBox::currentIndexChanged, this, &AppearanceSettingsPage::StyleChanged);
  InitStyle(ui_->combobox_style->currentIndex());

}

void AppearanceSettingsPage::Save() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  // Style
  s.setValue(kStyle, ui_->combobox_style->currentText());

  QString selected_style = ui_->combobox_style->currentData().toString();
  if (selected_style.compare(u"default"_s, Qt::CaseInsensitive) == 0) {
    selected_style = appearance_->default_style();
  }

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN32)
  s.setValue(kSystemThemeIcons, false);
#else
  s.setValue(kSystemThemeIcons, ui_->checkbox_system_icons->isChecked());
#endif

  // The accent color goes before the colors, the warm color set uses it for the highlight.
  // The default accent isn't saved, so a new default would be used.
  if (current_accent_color_ == Appearance::DefaultAccentColor()) {
    s.remove(kAccentColor);
  }
  else {
    s.setValue(kAccentColor, current_accent_color_);
  }
  Appearance::ReloadAccentColor();

  // Colors
  const ColorPreset color_preset = Utilities::StyleHasCustomPaletteColorsSupport(selected_style) ? SelectedColorPreset() : ColorPreset::System;
  const bool use_custom_color_set = color_preset == ColorPreset::Custom;
  s.setValue(kColorPreset, static_cast<int>(color_preset));
  // Kept for older versions, which only know the custom color set.
  s.setValue(kUseCustomColorSet, use_custom_color_set);

  const bool dark_mode = (Utilities::StyleHasDarkModeSupport(selected_style) || color_preset == ColorPreset::Warm) && ui_->checkbox_dark_mode->isChecked();
  s.setValue(kDarkMode, dark_mode);

  if (use_custom_color_set) {
    for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
      s.setValue(color_role.settings_key, current_colors_.value(color_role.role));
    }
  }
  else {
    ApplyColorPreset(color_preset, dark_mode);
    for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
      s.remove(color_role.settings_key);
    }
  }

  // Layout
  s.setValue(kRowDensity, ui_->combobox_row_density->currentData().toInt());
  s.setValue(kShowFormatBadge, ui_->checkbox_show_format_badge->isChecked());
  s.setValue(kShowAnalyzer, ui_->checkbox_show_analyzer->isChecked());

  // Currently playing song color
  if (ui_->playlist_playing_song_color_system->isChecked()) {
    s.setValue(kPlaylistPlayingSongColor, QColor());
  }
  else {
    s.setValue(kPlaylistPlayingSongColor, current_playlist_playing_song_color_);
  }

  // Playlist background image
  background_image_filename_ = ui_->background_image_filename->text();
  if (ui_->use_default_background->isChecked()) {
    background_image_type_ = BackgroundImageType::Default;
  }
  else if (ui_->use_no_background->isChecked()) {
    background_image_type_ = BackgroundImageType::None;
  }
  else if (ui_->use_album_cover_background->isChecked()) {
    background_image_type_ = BackgroundImageType::Album;
  }
  else if (ui_->use_strawbs_background->isChecked()) {
    background_image_type_ = BackgroundImageType::Strawbs;
  }
  else if (ui_->use_custom_background_image->isChecked()) {
    background_image_type_ = BackgroundImageType::Custom;
  }
  s.setValue(kBackgroundImageType, static_cast<int>(background_image_type_));
  s.setValue(kBackgroundImageAlbumCoverWhenPlaying, ui_->checkbox_background_image_album_cover_when_playing->isChecked());

  if (background_image_type_ == BackgroundImageType::Custom) {
    s.setValue(kBackgroundImageFilename, background_image_filename_);
  }
  else {
    s.remove(kBackgroundImageFilename);
  }

  s.setValue(kBackgroundImageMaxSize, ui_->spinbox_background_image_maxsize->value());
  s.setValue(kBackgroundImagePosition, ui_->combobox_background_image_position->currentData().toInt());
  s.setValue(kBackgroundImageStretch, ui_->checkbox_background_image_stretch->isChecked());
  s.setValue(kBackgroundImageDoNotCut, ui_->checkbox_background_image_do_not_cut->isChecked());
  s.setValue(kBackgroundImageKeepAspectRatio, ui_->checkbox_background_image_keep_aspect_ratio->isChecked());

  s.setValue(kBackgroundImageBlurRadius, ui_->slider_background_image_blur->value());
  s.setValue(kBackgroundImageOpacityLevel, ui_->slider_background_image_opacity->value());

  // Button sizes
  s.setValue(kIconSizePlayControlButtons, ui_->spinbox_icon_size_play_control_buttons->value());
  s.setValue(kIconSizePlaylistButtons, ui_->spinbox_icon_size_playlist_buttons->value());
  s.setValue(kIconSizeLeftPanelButtons, ui_->spinbox_icon_size_left_panel_buttons->value());
  s.setValue(kIconSizeConfigureButtons, ui_->spinbox_icon_size_configure_buttons->value());

  s.endGroup();

  if (!MenuBarIsNative()) {
    s.beginGroup(MainWindowSettings::kSettingsGroup);
    s.setValue(MainWindowSettings::kShowMenuBar, ui_->checkbox_show_menu_bar->isChecked());
    s.endGroup();
  }

  appearance_->set_system_palette(system_palette_);

  // Cancel restores the look of the saved settings, these are the saved settings now, so clicking Cancel after Apply doesn't change the look back to how it was when the dialog was opened while keeping the settings.
  original_style_ = QApplication::style() ? QApplication::style()->objectName() : QString();
  original_dark_mode_ = dark_mode;
  original_color_preset_ = color_preset;
  original_colors_ = current_colors_;
  original_background_image_filename_ = background_image_filename_;
  original_playlist_playing_song_color_ = current_playlist_playing_song_color_;

}

void AppearanceSettingsPage::Cancel() {

  const QString current_style = QApplication::style() ? QApplication::style()->objectName() : QString();
  if (original_style_.compare(current_style, Qt::CaseInsensitive) != 0) {
    ApplyStyle(current_style, original_style_);
  }

  SetColorScheme(original_style_, original_dark_mode_);

  if (original_color_preset_ == ColorPreset::Custom) {
    Appearance::SetCustomPaletteColors(original_colors_);
  }
  else {
    ApplyColorPreset(original_color_preset_, original_dark_mode_);
  }

  background_image_filename_ = original_background_image_filename_;
  current_playlist_playing_song_color_ = original_playlist_playing_song_color_;

}

void AppearanceSettingsPage::InitStyle(const int index) {

  SetStyle(index, false);

}

void AppearanceSettingsPage::StyleChanged(const int index) {

  SetStyle(index, true);

}

void AppearanceSettingsPage::SetStyle(const int index, const bool apply) {

  const QString style_name = ui_->combobox_style->itemData(index).toString();
  SetStyle(style_name, apply);

}

void AppearanceSettingsPage::SetStyle(const QString &new_style, const bool apply) {

  QString current_style = QApplication::style() ? QApplication::style()->objectName() : QString();

  bool style_changed = false;
  if (apply) {
    style_changed = ApplyStyle(current_style, new_style);
    current_style = QApplication::style() ? QApplication::style()->objectName() : QString();
  }

  const QString style_for_caps = apply ? current_style : (new_style.compare("default"_L1, Qt::CaseInsensitive) == 0 ? appearance_->default_style() : new_style);
  const bool custom_palette_colors_support = Utilities::StyleHasCustomPaletteColorsSupport(style_for_caps);

  if (!custom_palette_colors_support && !ui_->use_system_color_set->isChecked()) {
    ui_->use_system_color_set->setChecked(true);
  }

  if (!DarkModeAvailable(style_for_caps) && ui_->checkbox_dark_mode->isChecked()) {
    ui_->checkbox_dark_mode->setChecked(false);
  }

  ui_->checkbox_dark_mode->setEnabled(DarkModeAvailable(style_for_caps));
  ui_->groupbox_colors->setEnabled(custom_palette_colors_support);

  if (style_changed) {
    // The color scheme goes first, the warm color set follows it.
    SetColorScheme(style_for_caps, ui_->checkbox_dark_mode->isChecked());
    QApplication::setPalette(QPalette());
    system_palette_ = QApplication::palette();
    if (ui_->use_custom_color_set->isChecked()) {
      ApplyCustomColors();
    }
    else if (ui_->use_warm_color_set->isChecked()) {
      ApplyColorPreset(ColorPreset::Warm, ui_->checkbox_dark_mode->isChecked());
    }
  }

}

bool AppearanceSettingsPage::ApplyStyle(const QString &current_style, const QString &new_style) {

  QString effective_new_style = new_style;
  if (new_style.compare("default"_L1, Qt::CaseInsensitive) == 0) {
    effective_new_style = appearance_->default_style();
  }
  if (current_style.compare(effective_new_style, Qt::CaseInsensitive) != 0) {
    qLog(Debug) << "Changing style from" << current_style << "to" << effective_new_style;
    if (QApplication::setStyle(effective_new_style)) {
      qLog(Debug) << "Style is set to" << effective_new_style;
      return true;
    }
    else {
      qLog(Warning) << "Could not set style" << effective_new_style;
    }
  }

  return false;

}

void AppearanceSettingsPage::DarkModeToggled(const bool checked) {

  const QString style_name = QApplication::style() ? QApplication::style()->name() : QString();
  SetColorScheme(style_name, checked);

  if (ui_->use_warm_color_set->isChecked()) {
    ApplyColorPreset(ColorPreset::Warm, checked);
  }

}

AppearanceSettings::ColorPreset AppearanceSettingsPage::SelectedColorPreset() const {

  if (ui_->use_custom_color_set->isChecked()) return ColorPreset::Custom;
  if (ui_->use_warm_color_set->isChecked()) return ColorPreset::Warm;
  return ColorPreset::System;

}

void AppearanceSettingsPage::ApplyColorPreset(const ColorPreset color_preset, const bool dark_mode) {

  switch (color_preset) {
    case ColorPreset::Custom:
      ApplyCustomColors();
      break;
    case ColorPreset::Warm:
      QApplication::setPalette(system_palette_);
      appearance_->ApplyWarmColors(dark_mode);
      break;
    case ColorPreset::System:
      QApplication::setPalette(system_palette_);
      break;
  }

}

bool AppearanceSettingsPage::DarkModeAvailable(const QString &style_name) const {

  return Utilities::StyleHasDarkModeSupport(style_name) || (ui_->use_warm_color_set->isChecked() && Utilities::StyleHasCustomPaletteColorsSupport(style_name));

}

QString AppearanceSettingsPage::ColorRoleLabel(const QPalette::ColorRole color_role) {

  switch (color_role) {
    case QPalette::Window:          return tr("Window");
    case QPalette::WindowText:      return tr("Window text");
    case QPalette::Base:            return tr("Base");
    case QPalette::AlternateBase:   return tr("Alternate base");
    case QPalette::ToolTipBase:     return tr("Tooltip base");
    case QPalette::ToolTipText:     return tr("Tooltip text");
    case QPalette::PlaceholderText: return tr("Placeholder text");
    case QPalette::Text:            return tr("Text");
    case QPalette::Button:          return tr("Button");
    case QPalette::ButtonText:      return tr("Button text");
    case QPalette::BrightText:      return tr("Bright text");
    default: return QString();
  }

}

void AppearanceSettingsPage::CreateColorSelectors() {

  QFormLayout *layout = ui_->layout_custom_colors;
  for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
    QPushButton *button = new QPushButton(ui_->widget_custom_colors);
    button->setToolTip(tr("Select color"));
    const QPalette::ColorRole color_role_role = color_role.role;
    QObject::connect(button, &QPushButton::pressed, this, [this, color_role_role]() { SelectColor(color_role_role); });
    layout->addRow(ColorRoleLabel(color_role_role) + u':', button);
    color_selectors_.insert(color_role_role, button);
  }

}

void AppearanceSettingsPage::SelectColor(const QPalette::ColorRole role) {

  const QColor color_selected = QColorDialog::getColor(current_colors_.value(role));
  if (!color_selected.isValid()) return;

  current_colors_[role] = color_selected;

  const auto it = color_selectors_.constFind(role);
  if (it != color_selectors_.constEnd() && it.value()) {
    UpdateColorSelectorColor(it.value(), color_selected);
  }

  ApplyCustomColors();

  set_changed();

}

void AppearanceSettingsPage::ApplyCustomColors() {
  Appearance::SetCustomPaletteColors(current_colors_);
}

void AppearanceSettingsPage::SetDarkColors() {

  // Switch to a custom color set and fill it with colors suitable for a dark theme.
  ui_->use_custom_color_set->setChecked(true);

  const QMap<QPalette::ColorRole, QColor> &dark_colors = Appearance::DarkColors();
  for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
    current_colors_[color_role.role] = dark_colors.value(color_role.role);
  }

  UpdateColorSelectorsColors();
  ApplyCustomColors();

  set_changed();

}

void AppearanceSettingsPage::UseCustomColorSetOptionChanged(const bool checked) {

  // Every color set option calls this when it's toggled, only the one which was checked applies its colors.
  if (!checked) return;

  ApplyColorPreset(SelectedColorPreset(), ui_->checkbox_dark_mode->isChecked());

  const QString style_name = QApplication::style() ? QApplication::style()->name() : QString();
  ui_->checkbox_dark_mode->setEnabled(DarkModeAvailable(style_name));

}

void AppearanceSettingsPage::ResetToDefaultColors() {

  // Reset the custom color set back to the system default colors.
  const QPalette &p = system_palette_;
  for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
    current_colors_[color_role.role] = p.color(color_role.role);
  }

  UpdateColorSelectorsColors();

  if (ui_->use_custom_color_set->isChecked()) {
    ApplyCustomColors();
  }

  set_changed();

}

void AppearanceSettingsPage::UpdateColorSelectorsColors() const {

  for (auto it = color_selectors_.constBegin(); it != color_selectors_.constEnd(); ++it) {
    if (it.value()) {
      UpdateColorSelectorColor(it.value(), current_colors_.value(it.key()));
    }
  }

}

void AppearanceSettingsPage::UpdateColorSelectorColor(QWidget *color_selector, const QColor &color) {

  const QString css = QStringLiteral("background-color: rgb(%1, %2, %3); color: rgb(255, 255, 255); border: 1px dotted black;").arg(color.red()).arg(color.green()).arg(color.blue());
  if (color_selector->styleSheet() != css) {
    color_selector->setStyleSheet(css);
  }

}

void AppearanceSettingsPage::SelectBackgroundImage() {

  QString selected_filename = QFileDialog::getOpenFileName(this, tr("Select background image"), background_image_filename_, tr(kLoadImageFileFilter) + u";;"_s + tr(kAllFilesFilterSpec));
  if (selected_filename.isEmpty()) return;
  background_image_filename_ = selected_filename;
  ui_->background_image_filename->setText(background_image_filename_);

}

void AppearanceSettingsPage::UpdateBackgroundImageControls() {

  const bool fallback_selected = ui_->use_default_background->isChecked() || ui_->use_strawbs_background->isChecked() || ui_->use_custom_background_image->isChecked();
  ui_->checkbox_background_image_album_cover_when_playing->setEnabled(fallback_selected);
  ui_->widget_background_image_options->setEnabled(ui_->use_custom_background_image->isChecked() || ui_->use_album_cover_background->isChecked() || (fallback_selected && ui_->checkbox_background_image_album_cover_when_playing->isChecked()));

}

void AppearanceSettingsPage::BackgroundImageBlurLevelChanged(const int value) {
  ui_->label_background_image_blur_radius->setText(QStringLiteral("%1px").arg(value));
}

void AppearanceSettingsPage::BackgroundImageOpacityLevelChanged(const int percent) {
  ui_->label_background_image_opacity->setText(QStringLiteral("%1%").arg(percent));
}

void AppearanceSettingsPage::SelectAccentColor() {

  const QColor color_selected = QColorDialog::getColor(current_accent_color_, this, tr("Select the accent color"));
  if (!color_selected.isValid() || color_selected == current_accent_color_) return;
  current_accent_color_ = color_selected;
  UpdateColorSelectorColor(ui_->select_accent_color, current_accent_color_);

  set_changed();

}

void AppearanceSettingsPage::ResetAccentColor() {

  if (current_accent_color_ == Appearance::DefaultAccentColor()) return;
  current_accent_color_ = Appearance::DefaultAccentColor();
  UpdateColorSelectorColor(ui_->select_accent_color, current_accent_color_);

  set_changed();

}

bool AppearanceSettingsPage::MenuBarIsNative() const {

  const QMainWindow *mainwindow = dialog() ? dialog()->mainwindow() : nullptr;
  return mainwindow && mainwindow->menuBar()->isNativeMenuBar();

}

void AppearanceSettingsPage::PlaylistPlayingSongColorSystem(const bool checked) {

  if (checked) {
    current_playlist_playing_song_color_ = StyleHelper::highlightColor();
    UpdateColorSelectorColor(ui_->select_playlist_playing_song_color, current_playlist_playing_song_color_);
  }
  ui_->layout_playlist_playing_song_color_custom->setEnabled(!checked);
  ui_->select_playlist_playing_song_color->setEnabled(!checked);

}

void AppearanceSettingsPage::PlaylistPlayingSongSelectColor() {

  if (ui_->playlist_playing_song_color_system->isChecked()) return;

  QColor color_selected = QColorDialog::getColor(current_playlist_playing_song_color_);
  if (!color_selected.isValid()) return;
  current_playlist_playing_song_color_ = color_selected;
  UpdateColorSelectorColor(ui_->select_playlist_playing_song_color, current_playlist_playing_song_color_);

  set_changed();

}
