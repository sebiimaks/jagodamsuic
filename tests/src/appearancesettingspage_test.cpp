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

#include <memory>

#include "gtest_include.h"

#include <QApplication>
#include <QString>
#include <QColor>
#include <QPalette>
#include <QStyle>
#include <QPushButton>
#include <QRadioButton>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>

#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "core/appearance.h"
#include "settings/appearancesettingspage.h"
#include "constants/appearancesettings.h"
#include "constants/mainwindowsettings.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

class AppearanceSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings().remove(QLatin1String(AppearanceSettings::kSettingsGroup));
    RemoveShowMenuBar();
    Appearance::ReloadAccentColor();
    // The tests of the custom color set start from the system colors, the warm color set is the default and has its own tests.
    {
      Settings s;
      s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
      s.setValue(QLatin1String(AppearanceSettings::kColorPreset), static_cast<int>(AppearanceSettings::ColorPreset::System));
      s.endGroup();
    }
    // Native styles on Windows and macOS, and Breeze, don't support custom palette colors, then the custom colors are not saved, so the tests use Fusion with its own palette, which doesn't depend on the platform.
    original_style_ = QApplication::style()->name();
    ASSERT_NE(nullptr, QApplication::setStyle(u"Fusion"_s));
    QApplication::setPalette(QApplication::style()->standardPalette());
    appearance_ = make_shared<Appearance>();
    // The page uses the default style for the "default" entry in the style list.
    appearance_->set_default_style(QApplication::style()->objectName());
    system_window_color_ = QApplication::palette().color(QPalette::Window);
    dark_window_color_ = Appearance::DarkColors().value(QPalette::Window);
  }

  void TearDown() override {
    Settings().remove(QLatin1String(AppearanceSettings::kSettingsGroup));
    RemoveShowMenuBar();
    Appearance::ReloadAccentColor();
    if (!original_style_.isEmpty()) {
      QApplication::setStyle(original_style_);
    }
    QApplication::setPalette(QPalette());
  }

  // Switches to the custom color set with the dark colors, like clicking the button for dark colors.
  static void SelectDarkColors(AppearanceSettingsPage *page) {
    QPushButton *button_dark_colors = page->findChild<QPushButton*>(u"button_dark_colors"_s);
    ASSERT_NE(nullptr, button_dark_colors);
    Q_EMIT button_dark_colors->pressed();
  }

  static bool UseCustomColorSetChecked(AppearanceSettingsPage *page) {
    QRadioButton *radiobutton_use_custom_color_set = page->findChild<QRadioButton*>(u"use_custom_color_set"_s);
    return radiobutton_use_custom_color_set && radiobutton_use_custom_color_set->isChecked();
  }

  static bool UseWarmColorSetChecked(AppearanceSettingsPage *page) {
    QRadioButton *radiobutton_use_warm_color_set = page->findChild<QRadioButton*>(u"use_warm_color_set"_s);
    return radiobutton_use_warm_color_set && radiobutton_use_warm_color_set->isChecked();
  }

  // The page saves the setting for the menu bar with the settings of the main window.
  static void RemoveShowMenuBar() {
    Settings s;
    s.beginGroup(QLatin1String(MainWindowSettings::kSettingsGroup));
    s.remove(QLatin1String(MainWindowSettings::kShowMenuBar));
    s.endGroup();
  }

  // Starts from the default settings, without the color preset the fixture sets for the tests of the custom color set.
  static void RemoveColorPreset() {
    Settings s;
    s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
    s.remove(QLatin1String(AppearanceSettings::kColorPreset));
    s.endGroup();
  }

  QString original_style_;
  SharedPtr<Appearance> appearance_;
  QColor system_window_color_;
  QColor dark_window_color_;
};

// Cancel without Apply restores the look from when the dialog was opened.
TEST_F(AppearanceSettingsPageTest, CancelRestoresColors) {

  ASSERT_NE(system_window_color_, dark_window_color_);

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_FALSE(UseCustomColorSetChecked(&page));

  SelectDarkColors(&page);
  if (HasFatalFailure()) return;
  ASSERT_EQ(dark_window_color_, QApplication::palette().color(QPalette::Window));

  page.Reject();
  EXPECT_EQ(system_window_color_, QApplication::palette().color(QPalette::Window));

  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  EXPECT_FALSE(s.value(QLatin1String(AppearanceSettings::kUseCustomColorSet), false).toBool());
  s.endGroup();

}

// Regression test: Cancel after Apply restored the look from when the dialog was opened, while the applied settings were kept, so the look didn't match the settings until the next restart.
TEST_F(AppearanceSettingsPageTest, CancelAfterApplyKeepsAppliedColors) {

  ASSERT_NE(system_window_color_, dark_window_color_);

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_FALSE(UseCustomColorSetChecked(&page));

  SelectDarkColors(&page);
  if (HasFatalFailure()) return;
  page.Apply();

  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  ASSERT_TRUE(s.value(QLatin1String(AppearanceSettings::kUseCustomColorSet), false).toBool());
  s.endGroup();

  page.Reject();
  EXPECT_EQ(dark_window_color_, QApplication::palette().color(QPalette::Window));

}

// Without a saved preset the warm color set is used, in its light variant with the light Fusion palette of the tests.
TEST_F(AppearanceSettingsPageTest, WarmColorSetIsTheDefault) {

  RemoveColorPreset();

  AppearanceSettingsPage page(nullptr, appearance_);
  EXPECT_TRUE(UseWarmColorSetChecked(&page));
  EXPECT_FALSE(UseCustomColorSetChecked(&page));
  EXPECT_EQ(Appearance::WarmLightColors().value(QPalette::Window), QApplication::palette().color(QPalette::Window));

}

// Cancel after trying the custom colors goes back to the warm color set the dialog was opened with.
TEST_F(AppearanceSettingsPageTest, CancelRestoresWarmColors) {

  RemoveColorPreset();

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_TRUE(UseWarmColorSetChecked(&page));

  SelectDarkColors(&page);
  if (HasFatalFailure()) return;
  ASSERT_EQ(dark_window_color_, QApplication::palette().color(QPalette::Window));

  page.Reject();
  EXPECT_EQ(Appearance::WarmLightColors().value(QPalette::Window), QApplication::palette().color(QPalette::Window));

}

// The options of the layout start with their defaults, and Apply saves them.
TEST_F(AppearanceSettingsPageTest, ApplySavesLayoutOptions) {

  AppearanceSettingsPage page(nullptr, appearance_);
  QComboBox *combobox_row_density = page.findChild<QComboBox*>(u"combobox_row_density"_s);
  QCheckBox *checkbox_show_menu_bar = page.findChild<QCheckBox*>(u"checkbox_show_menu_bar"_s);
  QCheckBox *checkbox_show_format_badge = page.findChild<QCheckBox*>(u"checkbox_show_format_badge"_s);
  QCheckBox *checkbox_show_analyzer = page.findChild<QCheckBox*>(u"checkbox_show_analyzer"_s);
  ASSERT_NE(nullptr, combobox_row_density);
  ASSERT_NE(nullptr, checkbox_show_menu_bar);
  ASSERT_NE(nullptr, checkbox_show_format_badge);
  ASSERT_NE(nullptr, checkbox_show_analyzer);

  EXPECT_EQ(static_cast<int>(AppearanceSettings::kDefaultRowDensity), combobox_row_density->currentData().toInt());
  EXPECT_EQ(MainWindowSettings::kDefaultShowMenuBar, checkbox_show_menu_bar->isChecked());
  EXPECT_EQ(AppearanceSettings::kDefaultShowFormatBadge, checkbox_show_format_badge->isChecked());
  EXPECT_EQ(AppearanceSettings::kDefaultShowAnalyzer, checkbox_show_analyzer->isChecked());
  // Without the main window there's no native menu bar, which can't be hidden.
  EXPECT_FALSE(checkbox_show_menu_bar->isHidden());

  combobox_row_density->setCurrentIndex(combobox_row_density->findData(static_cast<int>(AppearanceSettings::RowDensity::Compact)));
  checkbox_show_menu_bar->setChecked(true);
  checkbox_show_format_badge->setChecked(false);
  checkbox_show_analyzer->setChecked(true);
  page.Apply();

  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  EXPECT_EQ(static_cast<int>(AppearanceSettings::RowDensity::Compact), s.value(QLatin1String(AppearanceSettings::kRowDensity), -1).toInt());
  EXPECT_FALSE(s.value(QLatin1String(AppearanceSettings::kShowFormatBadge), true).toBool());
  EXPECT_TRUE(s.value(QLatin1String(AppearanceSettings::kShowAnalyzer), false).toBool());
  // The default accent color isn't saved, so a new default would be used.
  EXPECT_FALSE(s.contains(QLatin1String(AppearanceSettings::kAccentColor)));
  s.endGroup();

  s.beginGroup(QLatin1String(MainWindowSettings::kSettingsGroup));
  EXPECT_TRUE(s.value(QLatin1String(MainWindowSettings::kShowMenuBar), false).toBool());
  s.endGroup();

}

// A chosen accent color is kept, and removed from the settings when it's reset to the default.
TEST_F(AppearanceSettingsPageTest, ResetAccentColorRemovesIt) {

  const QColor accent_color(0x20, 0x60, 0xC0);
  {
    Settings s;
    s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
    s.setValue(QLatin1String(AppearanceSettings::kAccentColor), accent_color);
    s.endGroup();
  }
  Appearance::ReloadAccentColor();
  ASSERT_EQ(accent_color, Appearance::AccentColor());

  AppearanceSettingsPage page(nullptr, appearance_);
  page.Apply();
  {
    Settings s;
    s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
    EXPECT_EQ(accent_color, s.value(QLatin1String(AppearanceSettings::kAccentColor)).value<QColor>());
    s.endGroup();
  }

  QPushButton *button_reset_accent_color = page.findChild<QPushButton*>(u"button_reset_accent_color"_s);
  ASSERT_NE(nullptr, button_reset_accent_color);
  Q_EMIT button_reset_accent_color->pressed();
  page.Apply();

  {
    Settings s;
    s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
    EXPECT_FALSE(s.contains(QLatin1String(AppearanceSettings::kAccentColor)));
    s.endGroup();
  }
  Appearance::ReloadAccentColor();
  EXPECT_EQ(Appearance::DefaultAccentColor(), Appearance::AccentColor());

}

// Regression test: Apply set the warm colors before it saved the new accent color, so the highlight of the palette kept the old accent.
TEST_F(AppearanceSettingsPageTest, ApplyUsesTheNewAccentInTheWarmColors) {

  RemoveColorPreset();
  const QColor accent_color(0x20, 0x60, 0xC0);
  {
    Settings s;
    s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
    s.setValue(QLatin1String(AppearanceSettings::kAccentColor), accent_color);
    s.endGroup();
  }
  Appearance::ReloadAccentColor();

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_TRUE(UseWarmColorSetChecked(&page));

  QPushButton *button_reset_accent_color = page.findChild<QPushButton*>(u"button_reset_accent_color"_s);
  ASSERT_NE(nullptr, button_reset_accent_color);
  Q_EMIT button_reset_accent_color->pressed();
  page.Apply();

  EXPECT_EQ(Appearance::DefaultAccentColor(), Appearance::AccentColor());
  EXPECT_EQ(Appearance::DefaultAccentColor(), QApplication::palette().color(QPalette::Highlight));

}

// Apply saves the preset, and keeps the setting older versions read for the custom color set off.
TEST_F(AppearanceSettingsPageTest, ApplySavesWarmColorPreset) {

  RemoveColorPreset();

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_TRUE(UseWarmColorSetChecked(&page));
  page.Apply();

  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  EXPECT_EQ(static_cast<int>(AppearanceSettings::ColorPreset::Warm), s.value(QLatin1String(AppearanceSettings::kColorPreset), -1).toInt());
  EXPECT_FALSE(s.value(QLatin1String(AppearanceSettings::kUseCustomColorSet), true).toBool());
  s.endGroup();

}

TEST_F(AppearanceSettingsPageTest, AlbumCoverDuringPlaybackPreservesTheCustomFallback) {

  AppearanceSettingsPage page(nullptr, appearance_);
  QCheckBox *album_cover = page.findChild<QCheckBox*>(u"checkbox_background_image_album_cover_when_playing"_s);
  QRadioButton *custom_image = page.findChild<QRadioButton*>(u"use_custom_background_image"_s);
  QLineEdit *filename = page.findChild<QLineEdit*>(u"background_image_filename"_s);
  ASSERT_NE(nullptr, album_cover);
  ASSERT_NE(nullptr, custom_image);
  ASSERT_NE(nullptr, filename);
  EXPECT_FALSE(album_cover->isChecked());
  custom_image->setChecked(true);
  filename->setText(u"/pictures/background.png"_s);
  album_cover->setChecked(true);
  page.Apply();

  // Cancel an unapplied change, then reopen: the fallback and the applied playback option remain saved.
  album_cover->setChecked(false);
  page.Reject();
  AppearanceSettingsPage reopened(nullptr, appearance_);
  EXPECT_TRUE(reopened.findChild<QCheckBox*>(u"checkbox_background_image_album_cover_when_playing"_s)->isChecked());
  EXPECT_TRUE(reopened.findChild<QRadioButton*>(u"use_custom_background_image"_s)->isChecked());
  EXPECT_EQ(u"/pictures/background.png"_s, reopened.findChild<QLineEdit*>(u"background_image_filename"_s)->text());

}

TEST_F(AppearanceSettingsPageTest, AlbumCoverOptionEnablesControlsForStaticBackgrounds) {

  AppearanceSettingsPage page(nullptr, appearance_);
  QCheckBox *album_cover = page.findChild<QCheckBox*>(u"checkbox_background_image_album_cover_when_playing"_s);
  QWidget *options = page.findChild<QWidget*>(u"widget_background_image_options"_s);
  ASSERT_NE(nullptr, album_cover);
  ASSERT_NE(nullptr, options);

  for (const QString &name : { u"use_default_background"_s, u"use_strawbs_background"_s, u"use_custom_background_image"_s }) {
    QRadioButton *choice = page.findChild<QRadioButton*>(name);
    ASSERT_NE(nullptr, choice);
    choice->setChecked(true);
    album_cover->setChecked(false);
    EXPECT_TRUE(album_cover->isEnabled());
    EXPECT_EQ(name == u"use_custom_background_image"_s, options->isEnabled());
    album_cover->setChecked(true);
    EXPECT_TRUE(options->isEnabled());
  }

  page.findChild<QRadioButton*>(u"use_no_background"_s)->setChecked(true);
  EXPECT_FALSE(album_cover->isEnabled());
  EXPECT_FALSE(options->isEnabled());
  page.findChild<QRadioButton*>(u"use_album_cover_background"_s)->setChecked(true);
  EXPECT_FALSE(album_cover->isEnabled());
  EXPECT_TRUE(options->isEnabled());

}

TEST_F(AppearanceSettingsPageTest, ExistingAlbumOnlyBackgroundRemainsAlbumOnly) {

  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    s.setValue(AppearanceSettings::kBackgroundImageType, 3);
  }
  AppearanceSettingsPage page(nullptr, appearance_);
  EXPECT_TRUE(page.findChild<QRadioButton*>(u"use_album_cover_background"_s)->isChecked());
  EXPECT_FALSE(page.findChild<QCheckBox*>(u"checkbox_background_image_album_cover_when_playing"_s)->isChecked());
  page.Save();
  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  EXPECT_EQ(3, s.value(AppearanceSettings::kBackgroundImageType).toInt());
  EXPECT_FALSE(s.value(AppearanceSettings::kBackgroundImageAlbumCoverWhenPlaying).toBool());

}

}  // namespace
