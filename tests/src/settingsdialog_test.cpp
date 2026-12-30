/*
 * Jagoda Music Player
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "config.h"
#include "gtest_include.h"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QMainWindow>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QTimer>
#include <QVBoxLayout>

#include "settings/settingsdialog.h"
#include "settings/settingspage.h"
#ifdef HAVE_QOBUZ
#  include "settings/qobuzsettingspage.h"
#endif

using namespace Qt::Literals::StringLiterals;

class SettingsDialogTest : public ::testing::Test {
 protected:
  class TestPage : public SettingsPage {
   public:
    explicit TestPage(SettingsDialog *owner) : SettingsPage(owner) { setLayout(new QVBoxLayout); }

    void Load() override {
      Init(this);
      set_changed();
    }

    void Save() override {
      ++saves;
      if (!quit_in_prompt) return;
      QDialog prompt(this);
      QTimer::singleShot(0, &prompt, [this, &prompt]() {
        dialog()->Exit();
        prompt.accept();
      });
      prompt.exec();
      EXPECT_TRUE(exiting());
    }

    int saves = 0;
    bool quit_in_prompt = false;
  };

  void CheckExitDuringSave(const QDialogButtonBox::StandardButton action) {
    auto *first = new TestPage(&dialog_);
    auto *second = new TestPage(&dialog_);
    dialog_.AddPage(SettingsDialog::Page::Behaviour, first);
    dialog_.AddPage(SettingsDialog::Page::Collection, second);
    dialog_.OpenAtPage(SettingsDialog::Page::Behaviour);
    ASSERT_TRUE(dialog_.isVisible());
    QSignalSpy reload(&dialog_, &SettingsDialog::ReloadSettings);
    QSignalSpy accepted(&dialog_, &QDialog::accepted);
    first->quit_in_prompt = true;
    auto *buttons = dialog_.findChild<QDialogButtonBox*>();
    ASSERT_NE(nullptr, buttons);
    buttons->button(action)->click();
    EXPECT_EQ(1, first->saves);
    EXPECT_EQ(0, second->saves);
    EXPECT_TRUE(reload.isEmpty());
    EXPECT_TRUE(accepted.isEmpty());
    EXPECT_FALSE(dialog_.isVisible());
    // A repeated quit and a queued page request must not reopen the dialog.
    dialog_.Exit();
    dialog_.OpenAtPage(SettingsDialog::Page::Collection);
    EXPECT_FALSE(dialog_.isVisible());
  }

  QMainWindow window_;
  SettingsDialog dialog_{&window_, nullptr};
};

TEST_F(SettingsDialogTest, QuitDuringApplySkipsRemainingPagesAndReload) {
  CheckExitDuringSave(QDialogButtonBox::Apply);
}

TEST_F(SettingsDialogTest, QuitDuringOkSkipsRemainingPagesAndReload) {
  CheckExitDuringSave(QDialogButtonBox::Ok);
}

#ifdef HAVE_QOBUZ
TEST_F(SettingsDialogTest, LateCredentialFailureDoesNotOpenAnotherPrompt) {
  QobuzSettingsPage page(&dialog_, nullptr, nullptr);
  dialog_.Exit();
  // Close a regressed message box from its nested event loop so the test fails
  // immediately instead of waiting for someone to answer it.
  QTimer::singleShot(0, &page, []() {
    if (auto *prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
      ADD_FAILURE() << "Unexpected settings warning during shutdown";
      prompt->reject();
    }
  });
  ASSERT_TRUE(QMetaObject::invokeMethod(&page, "ApiCredentialsFetchError", Qt::DirectConnection, Q_ARG(QString, u"Test failure"_s)));
}
#endif
