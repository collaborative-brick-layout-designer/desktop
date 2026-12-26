#pragma once

#include "import/look/LabColor.h"

#include <QImage>

namespace bld::hdrender {

using import::look::Lab;
using import::look::fromLab;
using import::look::toLab;

// `image` at `size`, each pixel the mean of the pixels it covers (the sizes
// divide evenly).
QImage shrunk(const QImage& image, QSize size);

}  // namespace bld::hdrender
