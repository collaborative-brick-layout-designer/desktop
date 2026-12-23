// The one rule for the part names a model may use, and the two places that
// look parts up by name.

#include "import/PartName.h"
#include "import/ldd/LDDAssets.h"
#include "import/ldraw/LDrawLibrary.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

using namespace bld;

namespace {

void write(const QString& path, const QByteArray& body) {
    ASSERT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    ASSERT_EQ(f.write(body), body.size());
}

}  // namespace

TEST(PartName, NamesOfLibraryPartsAreFine) {
    for (const char* name : { "3001.dat", "3001.DAT", "s\\3001s01.dat", "s/3001s01.dat", "S\\3001S01.DAT", "48\\4-4cyli.dat",
                              "8/4-4cyli.dat", "4-4cyli.dat", "973p1a.dat", "2 x 4 brick.dat", "part.v2.dat", "s//3001s01.dat",
                              "Primitives/LOD0/3001.g", " 3001.dat " })
        EXPECT_TRUE(import::isLibraryPartName(QString::fromLatin1(name))) << name;
    EXPECT_TRUE(import::isLibraryPartName(QStringLiteral("Dachstein-gr\u00fcn.dat")));
}

TEST(PartName, AnythingElseIsNotAPartName) {
    for (const char* name : { "", "  ", "/3001.dat", "\\3001.dat", "//folder/3001.dat", "\\\\folder\\3001.dat", "/\\folder/3001.dat",
                              " /3001.dat", "C:\\parts\\3001.dat", "c:3001.dat", "C:/parts/3001.dat", "3001.dat:x",
                              ":/parts/3001.dat", "qrc:/parts/3001.dat", "file:///parts/3001.dat", "https://example.invalid/3001.dat",
                              ".", "..", "./3001.dat", "../3001.dat", "..\\3001.dat", "s/../3001.dat", "s\\..\\..\\3001.dat",
                              "s/./3001.dat", "s/..", ".. /3001.dat", ".../3001.dat", "s/ /3001.dat", "30\n01.dat", "30\t01.dat",
                              "30\x7f" "01.dat" })
        EXPECT_FALSE(import::isLibraryPartName(QString::fromLatin1(name))) << name;
    EXPECT_FALSE(import::isLibraryPartName(QStringLiteral("3001") + QChar(0) + QStringLiteral(".dat")));
    EXPECT_TRUE(import::isLibraryPartName(QString(251, QLatin1Char('a')) + QStringLiteral(".dat")));
    EXPECT_FALSE(import::isLibraryPartName(QString(252, QLatin1Char('a')) + QStringLiteral(".dat")));
}

TEST(PartName, ANameThatIsNotALibraryNameIsNotFoundInTheLDrawLibrary) {
    QTemporaryDir dir;
    const QString root = dir.filePath(QStringLiteral("ldraw"));
    write(root + QStringLiteral("/parts/3001.dat"), "0 Brick\n");
    write(root + QStringLiteral("/parts/s/3001s01.dat"), "0 Sub\n");
    write(root + QStringLiteral("/p/48/4-4cyli.dat"), "0 Cylinder\n");
    write(dir.filePath(QStringLiteral("other/x.dat")), "0 Other\n");
    write(dir.filePath(QStringLiteral("own/y.dat")), "0 Own\n");
    import::LDrawLibrary lib(root);
    lib.setOverlayDirs({ dir.filePath(QStringLiteral("own")) });
    // From the library's root, from parts/ and p/, by its whole path, and
    // for names whose last part exists in the library or the model's own parts.
    for (const QString& name : { QStringLiteral("../other/x.dat"), QStringLiteral("..\\other\\x.dat"),
                                 QStringLiteral("../../other/x.dat"), QStringLiteral("s/../../../other/x.dat"),
                                 dir.filePath(QStringLiteral("other/x.dat")), QStringLiteral("../parts/3001.dat"),
                                 QStringLiteral("/3001.dat"), root + QStringLiteral("/parts/3001.dat"), QStringLiteral("../y.dat") })
        EXPECT_EQ(lib.resolve(name), QString()) << name.toStdString();
    const auto file = [&](const char* name) { return QFileInfo(lib.resolve(QString::fromLatin1(name))).fileName(); };
    EXPECT_EQ(file("3001.dat"), QStringLiteral("3001.dat"));
    EXPECT_EQ(file("3001.DAT"), QStringLiteral("3001.dat"));
    EXPECT_EQ(file("S\\3001S01.dat"), QStringLiteral("3001s01.dat"));
    EXPECT_EQ(file("s/3001s01.dat"), QStringLiteral("3001s01.dat"));
    EXPECT_EQ(file("48\\4-4cyli.dat"), QStringLiteral("4-4cyli.dat"));
    EXPECT_EQ(file("y.dat"), QStringLiteral("y.dat"));
}

TEST(PartName, ANameThatIsNotALibraryNameIsNotFoundInLddsDatabase) {
    QTemporaryDir dir;
    write(dir.filePath(QStringLiteral("ldd/db/Materials.xml")), "<Materials/>");
    write(dir.filePath(QStringLiteral("ldd/db/Primitives/LOD0/3001.g")), "shape");
    write(dir.filePath(QStringLiteral("ldd/other.g")), "other");
    import::LDDAssets assets;
    ASSERT_TRUE(assets.open(dir.filePath(QStringLiteral("ldd"))));
    EXPECT_EQ(assets.read(QStringLiteral("Primitives/LOD0/3001.g")), QByteArray("shape"));
    EXPECT_EQ(assets.read(QStringLiteral("Materials.xml")), QByteArray("<Materials/>"));
    EXPECT_EQ(assets.read(QStringLiteral("Primitives/LOD0/../../../other.g")), QByteArray());
}
