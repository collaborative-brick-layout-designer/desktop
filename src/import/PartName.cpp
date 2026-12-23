#include "PartName.h"

#include <QStringList>

#include <algorithm>

namespace bld::import {

bool isLibraryPartName(const QString& name) {
    constexpr qsizetype kMaxLength = 255;  // LDraw's longest is under 50
    QString n = name.trimmed();
    if (n.isEmpty() || name.size() > kMaxLength) return false;
    if (std::any_of(name.cbegin(), name.cend(), [](QChar c) {
            return c == QLatin1Char(':') || c.category() == QChar::Other_Control;
        }))
        return false;
    n.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (n.startsWith(QLatin1Char('/'))) return false;
    // "." and ".." are steps, not folders, however they are spaced.
    const QStringList steps = n.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    return std::none_of(steps.cbegin(), steps.cend(), [](const QString& step) {
        return std::all_of(step.cbegin(), step.cend(),
                           [](QChar c) { return c == QLatin1Char('.') || c == QLatin1Char(' '); });
    });
}

}  // namespace bld::import
