#include "HdSvg.h"

#include "HdRender.h"

#include <QXmlStreamReader>

#include <cmath>

#ifdef BLD_HD_SVG
#include <QPainter>
#include <QSvgRenderer>
#endif

namespace bld::hdrender {

QImage drawSvg(const QByteArray& svg, QSize gifSize, QString* error) {
    const auto fail = [error](const QString& why) {
        if (error) *error = QStringLiteral("the .svg: ") + why;
        return QImage();
    };
    QXmlStreamReader xml(svg);
    if (!xml.readNextStartElement() || xml.name() != QLatin1String("svg")) return fail(QStringLiteral("not an SVG"));
    const QStringList box = xml.attributes().value(QLatin1String("viewBox")).toString().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QSizeF studs = QSizeF(gifSize) / kGifPxPerStud;
    constexpr double kSame = 1e-6;
    if (box.size() != 4 || box[0].toDouble() != 0 || box[1].toDouble() != 0 || std::abs(box[2].toDouble() - studs.width()) > kSame
        || std::abs(box[3].toDouble() - studs.height()) > kSame)
        return fail(QStringLiteral("its viewBox must be \"0 0 %1 %2\", the .gif in studs").arg(studs.width()).arg(studs.height()));
    static const QStringList kAllowed{ QStringLiteral("g"),      QStringLiteral("path"),    QStringLiteral("rect"),
                                       QStringLiteral("circle"), QStringLiteral("ellipse"), QStringLiteral("polygon"),
                                       QStringLiteral("polyline"), QStringLiteral("line"),  QStringLiteral("title"),
                                       QStringLiteral("defs"),   QStringLiteral("linearGradient"), QStringLiteral("radialGradient"),
                                       QStringLiteral("stop") };
    while (!xml.atEnd())
        if (xml.readNext() == QXmlStreamReader::StartElement && !kAllowed.contains(xml.name()))
            return fail(QStringLiteral("shapes only, no <%1>").arg(xml.name()));
    if (xml.hasError()) return fail(xml.errorString());

#ifdef BLD_HD_SVG
    QSvgRenderer renderer(svg);
    if (!renderer.isValid()) return fail(QStringLiteral("Qt can't read it"));
    // Drawn bigger and scaled down: shapes that touch show less of a seam.
    constexpr int kFiner = 2;
    const QSize size = gifSize * kScale;
    QImage big(size * kFiner, QImage::Format_ARGB32_Premultiplied);
    if (big.isNull()) return fail(QStringLiteral("too big"));
    big.fill(Qt::transparent);
    QPainter p(&big);
    p.setRenderHint(QPainter::Antialiasing);
    renderer.render(&p, QRectF(QPointF(0, 0), QSizeF(big.size())));
    p.end();
    return big.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32);
#else
    return fail(QStringLiteral("this bld-hd-render was built without Qt SVG"));
#endif
}

}  // namespace bld::hdrender
