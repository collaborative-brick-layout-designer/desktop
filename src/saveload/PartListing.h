#pragma once

// BlueBrick's <NotListedInLibrary> in a part's or set's XML: true keeps the
// part out of the parts list and from being placed by itself; it's there
// for the sets that use it. The web's server sets it the same way
// (apps/server/src/utils/partXml.ts withNotListed).

#include <QString>

namespace bld::saveload {

// `xml` with the tag set to true (`notListed`) or taken out; the rest as it was.
QString withNotListed(const QString& xml, bool notListed);

// `xml` without its <ImportSource>...</ImportSource> blocks (the model's path
// on this computer, which stays here), and the white space in front of each.
QString withoutImportSource(const QString& xml);
// `xml` with the model's name for its path in <SourcePath>: a part file that
// goes along with a layout.
QByteArray withOriginalName(const QByteArray& xml);

// The same, to the file at `filePath`. False with a message in `error` when
// it can't be read or written.
bool setNotListed(const QString& filePath, bool notListed, QString* error = nullptr);

}  // namespace bld::saveload
