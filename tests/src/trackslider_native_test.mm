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
 */

#import <AppKit/AppKit.h>

#include <memory>

#include "gtest_include.h"

#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QList>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPoint>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTest>
#include <QVBoxLayout>
#include <QWidget>

#include "widgets/searchfield.h"
#include "widgets/trackslider.h"
#include "widgets/tracksliderpopup.h"
#include "widgets/tracksliderslider.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class TrackSliderNativeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (QApplication::platformName() != "cocoa"_L1) {
      GTEST_SKIP() << "Requires native AppKit mouse routing";
    }

    window_ = std::make_unique<QMainWindow>();
    window_->resize(600, 300);
    auto *central = new QWidget(window_.get());
    window_->setCentralWidget(central);
    auto *layout = new QVBoxLayout(central);
    auto *header = new QFrame(central);
    auto *header_layout = new QHBoxLayout(header);
    header_layout->addStretch();
    auto *search = new SearchField(header);
    search->setFixedWidth(180);
    header_layout->addWidget(search);
    layout->addWidget(header);
    layout->addWidget(new QWidget(central), 1);
    track_ = new TrackSlider(central);
    layout->addWidget(track_);
    track_->Init();
    track_->SetCanSeek(true);
    track_->SetValue(3000, 202000);
    slider_ = track_->findChild<TrackSliderSlider*>();
    popup_ = window_->findChild<TrackSliderPopup*>();
    ASSERT_NE(nullptr, slider_);
    ASSERT_NE(nullptr, popup_);
    QObject::connect(track_, &TrackSlider::ValueChangedSeconds, track_, [this](const quint64 seconds) { seeks_.append(seconds); });

    window_->show();
    QTest::qWait(50);
    root_view_ = reinterpret_cast<NSView*>(window_->internalWinId());
    ASSERT_NE(nullptr, root_view_);
    native_window_ = [root_view_ window];
    ASSERT_NE(nullptr, native_window_);
  }

  void TearDown() override {
    if (window_) window_->hide();
    window_.reset();
    QApplication::processEvents();
  }

  void Hover(const QPoint &pos) {
    QMouseEvent move(QEvent::MouseMove, pos, slider_->mapToGlobal(pos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(slider_, &move);
    popup_->raise();
    QTest::qWait(20);
  }

  NSPoint NativePosition(const QPoint &pos) const {
    const QPoint point = slider_->mapTo(window_.get(), pos);
    return [root_view_ convertPoint:NSMakePoint(point.x(), point.y()) toView:nil];
  }

  NSView *NativeHit(const QPoint &pos) const {
    NSView *content = [native_window_ contentView];
    return [content hitTest:[[content superview] convertPoint:NativePosition(pos) fromView:nil]];
  }

  void Mouse(const NSEventType type, const QPoint &pos) {
    NSEvent *event = [NSEvent mouseEventWithType:type
                                     location:NativePosition(pos)
                                modifierFlags:0
                                    timestamp:1.0
                                 windowNumber:[native_window_ windowNumber]
                                      context:nil
                                  eventNumber:1
                                   clickCount:1
                                     pressure:type == NSEventTypeLeftMouseUp ? 0.0 : 1.0];
    [NSApp sendEvent:event];
    QApplication::processEvents();
  }

  std::unique_ptr<QMainWindow> window_;
  TrackSlider *track_ = nullptr;
  TrackSliderSlider *slider_ = nullptr;
  TrackSliderPopup *popup_ = nullptr;
  NSView *root_view_ = nil;
  NSWindow *native_window_ = nil;
  QList<quint64> seeks_;
};

// The native search field promotes sibling widgets to native views. Qt's
// TransparentForMouseEvents alone does not make the popup's NSView transparent
// to AppKit hit testing, so its invisible lower margin used to eat bar clicks.
TEST_F(TrackSliderNativeTest, HoverPopupDoesNotInterceptNativeClick) {
  const QPoint point(slider_->width() * 2 / 3, slider_->height() / 2);
  Mouse(NSEventTypeLeftMouseDown, point);
  Mouse(NSEventTypeLeftMouseUp, point);
  ASSERT_GT(slider_->value(), 100000);
  track_->SetValue(3000, 202000);
  seeks_.clear();

  Hover(point);
  ASSERT_TRUE(popup_->isVisible());
  ASSERT_NE(WId(0), popup_->internalWinId());
  ASSERT_TRUE(popup_->rect().contains(popup_->mapFromGlobal(slider_->mapToGlobal(point))));
  NSView *expected_view = reinterpret_cast<NSView*>(slider_->effectiveWinId());
  NSView *hit = NativeHit(point);
  EXPECT_TRUE(hit == expected_view || [hit isDescendantOf:expected_view]);

  Mouse(NSEventTypeLeftMouseDown, point);
  Mouse(NSEventTypeLeftMouseUp, point);
  EXPECT_GT(slider_->value(), 100000);
  ASSERT_FALSE(seeks_.isEmpty());
  EXPECT_NEAR(134, seeks_.last(), 4);
  EXPECT_FALSE(slider_->isSliderDown());
}

TEST_F(TrackSliderNativeTest, HoverPopupDoesNotInterceptNativeHandleDrag) {
  QStyleOptionSlider option;
  option.initFrom(slider_);
  option.orientation = slider_->orientation();
  option.minimum = slider_->minimum();
  option.maximum = slider_->maximum();
  option.sliderPosition = slider_->sliderPosition();
  option.sliderValue = slider_->value();
  const QPoint from = slider_->style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, slider_).center();
  const QPoint to(slider_->width() * 3 / 4, slider_->height() / 2);
  Hover(from);
  ASSERT_TRUE(popup_->isVisible());

  Mouse(NSEventTypeLeftMouseDown, from);
  EXPECT_TRUE(slider_->isSliderDown());
  Mouse(NSEventTypeLeftMouseDragged, to);
  Mouse(NSEventTypeLeftMouseUp, to);
  EXPECT_GT(slider_->value(), 130000);
  EXPECT_FALSE(seeks_.isEmpty());
  EXPECT_FALSE(slider_->isSliderDown());
}

}  // namespace
