#include "PartPixmap.h"

#include <QPainter>
#include <QStyleOptionGraphicsItem>

#include <algorithm>
#include <cmath>

namespace bld::rendering {

PartPixmap::PartPixmap(const QPixmap& own, parts::PartsLibrary& lib, QString key, QGraphicsItem* parent)
    : QGraphicsPixmapItem(own, parent), lib_(lib), key_(std::move(key)) {}

void PartPixmap::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) {
    if (generation_ != lib_.hdGeneration()) {
        hd_ = lib_.hdLevels(key_);
        generation_ = lib_.hdGeneration();
    }
    if (!hd_) {
        QGraphicsPixmapItem::paint(painter, option, widget);
        return;
    }
    // Only a part drawn at BlueBrick's 8 px a stud has an HD picture.
    const QTransform t = painter->combinedTransform();
    const double scale = std::sqrt(std::abs(t.determinant())) * painter->device()->devicePixelRatio();
    const QPixmap picture = lib_.hdPixmap(*hd_, 8.0 * scale);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, transformationMode() == Qt::SmoothTransformation);
    painter->drawPixmap(QRectF(offset(), QSizeF(pixmap().size())), picture, QRectF(picture.rect()));
    if (!(option->state & QStyle::State_Selected)) return;
    // The dashed frame Qt draws around a picked picture item.
    const QRectF onScreen = painter->transform().mapRect(boundingRect());
    if (std::min(onScreen.width(), onScreen.height()) < 1.0) return;
    const QRectF frame = boundingRect().adjusted(0.5, 0.5, -0.5, -0.5);
    const QColor fg = option->palette.windowText().color();
    const auto opposite = [](int v) { return v > 127 ? 0 : 255; };
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(QColor(opposite(fg.red()), opposite(fg.green()), opposite(fg.blue())), 0, Qt::SolidLine));
    painter->drawRect(frame);
    painter->setPen(QPen(option->palette.windowText(), 0, Qt::DashLine));
    painter->drawRect(frame);
}

}  // namespace bld::rendering
