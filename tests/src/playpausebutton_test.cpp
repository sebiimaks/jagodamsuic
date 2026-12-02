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

#include "gtest_include.h"

#include <QWidget>
#include <QHBoxLayout>
#include <QSize>
#include <QSizePolicy>

#include "widgets/playpausebutton.h"

// Regression test: the button had a fixed size and drew its icon at half of it, so the size of the play control buttons from the settings changed the other buttons but not this one.
TEST(PlayPauseButtonTest, SizeFollowsTheIconSize) {

  QWidget window;
  QHBoxLayout *layout = new QHBoxLayout(&window);
  PlayPauseButton *button = new PlayPauseButton(&window);
  layout->addWidget(button);

  const int default_size = PlayPauseButton::kDefaultIconSize * 2;
  EXPECT_EQ(QSize(default_size, default_size), button->sizeHint());
  EXPECT_EQ(QSizePolicy::Fixed, button->sizePolicy().horizontalPolicy());
  EXPECT_EQ(QSizePolicy::Fixed, button->sizePolicy().verticalPolicy());

  button->setIconSize(QSize(32, 32));
  EXPECT_EQ(QSize(64, 64), button->sizeHint());

  layout->activate();
  EXPECT_EQ(QSize(64, 64), button->size());

}
