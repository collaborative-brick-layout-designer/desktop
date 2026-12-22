#pragma once

// The ending of a file someone names in a Save dialog.

#include <QString>
#include <QStringList>

class QWidget;

namespace bld::ui {

// `path` with `ending` (".pdf") when it has none of `endings`. A dot in the
// name isn't an ending ("Show 2026.12"). The Save dialog asked about the
// name that was typed, so when the one with the ending added is there
// already, this asks before it is replaced; empty: they said no.
QString withEnding(QWidget* parent, const QString& path, const QString& ending, const QStringList& endings);
inline QString withEnding(QWidget* parent, const QString& path, const QString& ending) {
    return withEnding(parent, path, ending, { ending });
}

} // namespace bld::ui
