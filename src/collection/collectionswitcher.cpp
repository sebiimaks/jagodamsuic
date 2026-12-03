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

#include <QApplication>
#include <QToolButton>
#include <QStyle>
#include <QMenu>
#include <QAction>
#include <QActionGroup>
#include <QList>
#include <QChar>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QPainter>
#include <QPen>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QVariant>
#include <QPaintEvent>
#include <QEvent>

#include "core/appearance.h"
#include "core/themetokens.h"
#include "core/symboliciconengine.h"
#include "collectionlist.h"
#include "collectionswitcher.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kHeight = 32;
constexpr int kPadding = 8;
constexpr int kSpacing = 4;
constexpr int kChevronSize = 16;
constexpr qreal kRadius = 8.0;
// The box is half again as wide as the name with the chevron, so it reads as a dropdown and a name has room.
constexpr qreal kWidthFactor = 1.5;

// Buttons and menus would make a shortcut of a letter after an &, a name is shown as it is.
QString EscapeAmpersands(QString text) {

  return text.replace(u'&', u"&&"_s);

}

// The name is shown like the title in the header of the drawer.
QFont TitleFont(const QFont &font) {

  QFont title_font = font;
  title_font.setWeight(QFont::DemiBold);
  return title_font;

}

}  // namespace

CollectionSwitcher::CollectionSwitcher(QWidget *parent)
    : QToolButton(parent),
      collection_list_(nullptr),
      menu_(new QMenu(this)),
      collection_actions_(new QActionGroup(this)),
      action_new_collection_(new QAction(tr("New collection..."), this)),
      action_manage_collections_(new QAction(tr("Manage collections..."), this)) {

  setObjectName(u"collection_switcher"_s);
  // The font of the title it replaces, tool buttons have a smaller font on some platforms.
  setFont(QApplication::font("QLabel"));
  setAttribute(Qt::WA_Hover);
  setAutoRaise(true);
  setPopupMode(QToolButton::InstantPopup);
  setToolButtonStyle(Qt::ToolButtonTextOnly);
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  setToolTip(tr("Choose the collection to show"));
  setMenu(menu_);

  collection_actions_->setExclusive(true);
  QObject::connect(collection_actions_, &QActionGroup::triggered, this, &CollectionSwitcher::CollectionActionTriggered);
  QObject::connect(action_new_collection_, &QAction::triggered, this, &CollectionSwitcher::NewCollectionRequested);
  QObject::connect(action_manage_collections_, &QAction::triggered, this, &CollectionSwitcher::ManageCollectionsRequested);

  Reload();

}

void CollectionSwitcher::SetCollectionList(CollectionList *collection_list) {

  if (collection_list_) {
    QObject::disconnect(collection_list_, nullptr, this, nullptr);
  }

  collection_list_ = collection_list;

  if (collection_list_) {
    QObject::connect(collection_list_, &CollectionList::Changed, this, &CollectionSwitcher::Reload);
    QObject::connect(collection_list_, &CollectionList::CurrentChanged, this, &CollectionSwitcher::UpdateCurrent);
  }

  Reload();

}

void CollectionSwitcher::Reload() {

  // The actions of the collections are made again, the commands are kept.
  const QList<QAction*> collection_actions = collection_actions_->actions();
  for (QAction *action : collection_actions) {
    collection_actions_->removeAction(action);
    delete action;
  }
  menu_->clear();

  if (collection_list_) {
    const auto add_collection_action = [this](const QString &text, const int id) {
      QAction *action = new QAction(EscapeAmpersands(text), collection_actions_);
      action->setCheckable(true);
      action->setData(id);
      collection_actions_->addAction(action);
      menu_->addAction(action);
    };
    for (const CollectionList::Item &item : collection_list_->items()) {
      add_collection_action(item.name, item.id);
    }
    if (collection_list_->count() > 1) {
      add_collection_action(collection_list_->name(CollectionList::kAllCollectionsId), CollectionList::kAllCollectionsId);
    }
    menu_->addSeparator();
  }

  menu_->addAction(action_new_collection_);
  menu_->addAction(action_manage_collections_);

  UpdateCurrent();

}

void CollectionSwitcher::UpdateCurrent() {

  const int current_id = collection_list_ ? collection_list_->current_id() : -1;
  const QList<QAction*> collection_actions = collection_actions_->actions();
  for (QAction *action : collection_actions) {
    action->setChecked(action->data().toInt() == current_id);
  }

  const QString name = CurrentName();
  setText(EscapeAmpersands(name));
  setAccessibleName(name.isEmpty() ? tr("Collection") : tr("Collection: %1").arg(name));

  updateGeometry();
  update();

}

void CollectionSwitcher::CollectionActionTriggered(QAction *action) {

  if (!collection_list_ || !action) return;

  collection_list_->SetCurrent(action->data().toInt());
  // The current collection can stay the same, then its action is checked again.
  UpdateCurrent();

}

QString CollectionSwitcher::CurrentName() const {

  return collection_list_ ? collection_list_->name(collection_list_->current_id()) : QString();

}

QSize CollectionSwitcher::sizeHint() const {

  const QFontMetricsF metrics(TitleFont(font()));
  const qreal content_width = kPadding + std::ceil(metrics.horizontalAdvance(CurrentName())) + kSpacing + kChevronSize + kPadding;
  return QSize(static_cast<int>(std::ceil(content_width * kWidthFactor)), std::max(kHeight, static_cast<int>(std::ceil(metrics.height())) + kPadding));

}

QSize CollectionSwitcher::minimumSizeHint() const {

  // A long name is elided.
  const QFontMetrics metrics(TitleFont(font()));
  return QSize(kPadding + metrics.horizontalAdvance(QChar(0x2026)) + kSpacing + kChevronSize + kPadding, std::max(kHeight, metrics.height() + kPadding));

}

void CollectionSwitcher::paintEvent(QPaintEvent *e) {

  Q_UNUSED(e)

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);

  const ThemeTokens tokens = ThemeTokens::FromPalette(palette(), Appearance::AccentColor());

  p.setPen(Qt::NoPen);
  if (isDown() || menu_->isVisible()) {
    p.setBrush(tokens.press);
    p.drawRoundedRect(QRectF(rect()), kRadius, kRadius);
  }
  else if (underMouse() && isEnabled()) {
    p.setBrush(tokens.hover);
    p.drawRoundedRect(QRectF(rect()), kRadius, kRadius);
  }

  // The name is at the start of the box and the chevron at its end.
  // The width of the name is compared in fractional pixels, so a name which just fits isn't elided.
  const QFont title_font = TitleFont(font());
  const QFontMetricsF metrics(title_font);
  const QString name = CurrentName();
  const int text_width = std::max(0, width() - kPadding - kSpacing - kChevronSize - kPadding);
  const QString text = metrics.horizontalAdvance(name) <= text_width ? name : metrics.elidedText(name, Qt::ElideRight, text_width);
  const QRect text_rect = QStyle::visualRect(layoutDirection(), rect(), QRect(kPadding, 0, text_width, height()));
  const QRect chevron_rect = QStyle::visualRect(layoutDirection(), rect(), QRect(width() - kPadding - kChevronSize, (height() - kChevronSize) / 2, kChevronSize, kChevronSize));

  p.setFont(title_font);
  p.setPen(isEnabled() ? tokens.text : tokens.text_muted);
  p.drawText(text_rect, Qt::AlignLeft | Qt::AlignVCenter, text);
  SymbolicIconEngine::Draw(&p, u"symbolic-chevron-down"_s, QRectF(chevron_rect), isEnabled() ? tokens.text_secondary : tokens.text_muted);

  // Only the keyboard focuses the button, like the buttons of the rail.
  if (hasFocus()) {
    p.setPen(QPen(tokens.accent, 2.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0), kRadius - 1.0, kRadius - 1.0);
  }

}

void CollectionSwitcher::changeEvent(QEvent *e) {

  QToolButton::changeEvent(e);

  if (e->type() == QEvent::FontChange || e->type() == QEvent::StyleChange) {
    updateGeometry();
  }

}
