#pragma once

// Drawings of our own for bld-hd-render: parts no model exists for, such as
// tables, as SVG files.

#include <QByteArray>
#include <QImage>
#include <QSize>
#include <QString>

namespace bld::hdrender {

// The drawing at 32 px a stud for a .gif of this size. Its viewBox is in
// studs, "0 0 width height" of the .gif, so it lines up with the old picture.
// It may hold shapes only: text would depend on the fonts installed, and a
// picture in it would be no drawing. A null image, with the reason in *error,
// when it can't be drawn like that.
QImage drawSvg(const QByteArray& svg, QSize gifSize, QString* error = nullptr);

}  // namespace bld::hdrender
