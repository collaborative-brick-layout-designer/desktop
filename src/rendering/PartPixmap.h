#pragma once

// A part's picture on the map: the part's own, or its HD picture while an
// HD pack that has one is on. The item is as big as the part's own picture
// whichever it draws, so nothing measured on it changes, and a pack turned
// on or off only needs a repaint.

#include "../parts/PartsLibrary.h"

#include <QGraphicsPixmapItem>

namespace bld::rendering {

class PartPixmap : public QGraphicsPixmapItem {
public:
    // `lib` must outlive the item. `own` is lib.pixmap(key).
    PartPixmap(const QPixmap& own, parts::PartsLibrary& lib, QString key, QGraphicsItem* parent = nullptr);
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

private:
    parts::PartsLibrary& lib_;
    QString key_;
    parts::PartsLibrary::HdLevelsPtr hd_;
    int generation_ = -2;  // of hd_: never asked yet
};

}  // namespace bld::rendering
