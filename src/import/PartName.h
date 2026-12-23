#pragma once

#include <QString>

namespace bld::import {

// Whether `name` is a part name as LDraw and LDD models write them: a file
// name, with a folder of the parts library in front where it needs one
// ("3001.dat", "s\3001s01.dat", "48/4-4cyli.dat"). Anything else names no
// part, on every system alike. Looks at the text only.
bool isLibraryPartName(const QString& name);

}  // namespace bld::import
