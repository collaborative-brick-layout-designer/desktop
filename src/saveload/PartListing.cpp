#include "PartListing.h"

#include "../core/OriginalFiles.h"

#include <QFile>
#include <QObject>
#include <QSaveFile>
#include <QStringView>

namespace bld::saveload {

namespace {

// What the regular expression these replace took as `\s`: the ASCII white space.
bool isSpace(QChar c) {
    const ushort u = c.unicode();
    return u == ' ' || (u >= '\t' && u <= '\r');
}

constexpr qsizetype kNoMore = -2;  // `elementEnd`: nothing later can match either

// Removes each element that starts with `open`, as found by `elementEnd`
// (the index just past the element, -1 when `open` here isn't one to
// remove, or kNoMore when no later one can be either), together with the white space in front of it. The tag is looked
// up first and the white space walked back over afterwards (never past the
// previous removal), so the time is linear in the text's length however long
// a run of white space is; a regular expression starting with `\s*` is not.
template <typename EndFn>
QString removeElements(const QString& xml, QLatin1String open, EndFn elementEnd) {
    QString out;
    qsizetype kept = 0;  // xml[kept..] is not copied yet
    qsizetype from = 0;
    for (;;) {
        const qsizetype at = xml.indexOf(open, from);
        if (at < 0) break;
        const qsizetype end = elementEnd(at);
        if (end == kNoMore) break;
        if (end < 0) {
            from = at + 1;
            continue;
        }
        qsizetype start = at;
        while (start > kept && isSpace(xml.at(start - 1))) --start;
        out.append(QStringView(xml).mid(kept, start - kept));
        kept = end;
        from = end;
    }
    if (kept == 0) return xml;
    out.append(QStringView(xml).mid(kept));
    return out;
}

// The index just past the first `<part ...>` or `<group ...>` start tag, or
// -1. Found without backtracking: the same tag the expression
// `<(part|group)(\s[^>]*)?>` finds first, in time linear in the text.
qsizetype endOfRootTag(const QString& xml) {
    qsizetype from = 0;
    for (;;) {
        const qsizetype at = xml.indexOf(QLatin1Char('<'), from);
        if (at < 0) return -1;
        const QStringView rest = QStringView(xml).mid(at);
        const bool isPart = rest.startsWith(QLatin1String("<part"));
        if (!isPart && !rest.startsWith(QLatin1String("<group"))) {
            from = at + 1;
            continue;
        }
        const qsizetype nameEnd = at + (isPart ? 5 : 6);
        if (nameEnd < xml.size()) {
            if (xml.at(nameEnd) == QLatin1Char('>')) return nameEnd + 1;
            if (isSpace(xml.at(nameEnd))) {
                const qsizetype gt = xml.indexOf(QLatin1Char('>'), nameEnd + 1);
                if (gt < 0) return -1;  // no '>' anywhere after: no later tag can end either
                return gt + 1;
            }
        }
        from = at + 1;
    }
}

}  // namespace

QString withNotListed(const QString& xml, bool notListed) {
    const QLatin1String name("<NotListedInLibrary");
    const QLatin1String close("</NotListedInLibrary>");
    QString out = removeElements(xml, name, [&](qsizetype at) -> qsizetype {
        qsizetype i = at + name.size();
        // <NotListedInLibrary  />
        qsizetype j = i;
        while (j < xml.size() && isSpace(xml.at(j))) ++j;
        if (xml.mid(j, 2) == QLatin1String("/>")) return j + 2;
        // <NotListedInLibrary>text without tags</NotListedInLibrary>
        if (i < xml.size() && xml.at(i) == QLatin1Char('>')) {
            const qsizetype lt = xml.indexOf(QLatin1Char('<'), i + 1);
            if (lt >= 0 && xml.mid(lt, close.size()) == close) return lt + close.size();
        }
        return -1;
    });
    if (!notListed) return out;
    const qsizetype rootEnd = endOfRootTag(out);
    if (rootEnd < 0) return out;
    out.insert(rootEnd, QStringLiteral("\n\t<NotListedInLibrary>true</NotListedInLibrary>"));
    return out;
}

QString withoutImportSource(const QString& xml) {
    const QLatin1String open("<ImportSource>");
    const QLatin1String close("</ImportSource>");
    return removeElements(xml, open, [&](qsizetype at) -> qsizetype {
        const qsizetype c = xml.indexOf(close, at + open.size());
        return c < 0 ? kNoMore : c + close.size();
    });
}

QByteArray withOriginalName(const QByteArray& xml) {
    const QByteArray open = QByteArrayLiteral("<SourcePath>"), close = QByteArrayLiteral("</SourcePath>");
    QByteArray out = xml;
    for (qsizetype at = out.indexOf(open); at >= 0; at = out.indexOf(open, at)) {
        at += open.size();
        const qsizetype end = out.indexOf(close, at);
        if (end < 0) break;
        const QByteArray name = core::originals::nameOf(QString::fromUtf8(out.mid(at, end - at)).trimmed()).toUtf8();
        out.replace(at, end - at, name);
        at += name.size();
    }
    return out;
}

bool setNotListed(const QString& filePath, bool notListed, QString* error) {
    QFile in(filePath);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error) *error = QObject::tr("Could not read %1").arg(filePath);
        return false;
    }
    const QString before = QString::fromUtf8(in.readAll());
    in.close();
    const QString after = withNotListed(before, notListed);
    if (after == before) return true;
    QSaveFile out(filePath);
    if (!out.open(QIODevice::WriteOnly) || out.write(after.toUtf8()) < 0 || !out.commit()) {
        if (error) *error = QObject::tr("Could not write %1").arg(filePath);
        return false;
    }
    return true;
}

}  // namespace bld::saveload
