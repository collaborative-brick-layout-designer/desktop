// An operating session belongs to the layout it was started in: in a copy
// it is paused (the server's history/pauseSessions.ts does the same).

#include "DialogAnswers.h"

#include "core/Map.h"
#include "import/LayoutFile.h"
#include "parts/PartsLibrary.h"
#include "saveload/BbmReader.h"
#include "saveload/SidecarIO.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QUndoStack>

#include <functional>
#include <utility>
#include <vector>

using namespace bld;

// A layout saved under another name while a session runs is a copy, and the
// session in it is paused, its clock stopped at the last thing logged; the
// file itself, saved and opened again, keeps its session as it was.
TEST(SessionCopies, ASessionIsPausedInACopyAndKeptInTheSameFile) {
    QTemporaryDir dir;
    parts::PartsLibrary parts;
    ui::MainWindow window(parts);
    const QString path = dir.filePath(QStringLiteral("club.bld-layout"));
    auto map = saveload::readBbm(QStringLiteral(BLD_BBM_CORPUS_DIR "/tight-corner.bbm")).map;
    ASSERT_TRUE(map);
    const auto running = [](const QString& layout) {
        return QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("os-1") },
                                        { QStringLiteral("name"), QStringLiteral("Session 1") },
                                        { QStringLiteral("status"), QStringLiteral("running") },
                                        { QStringLiteral("host"), QStringLiteral("hana") },
                                        { QStringLiteral("layout"), layout },
                                        { QStringLiteral("startedAt"), 1000 } } };
    };
    map->sidecar.opsSessions = running(QString());
    map->sidecar.opsLog = QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("log-1") },
                                                   { QStringLiteral("session"), QStringLiteral("os-1") },
                                                   { QStringLiteral("at"), 5000 },
                                                   { QStringLiteral("by"), QStringLiteral("hana") },
                                                   { QStringLiteral("kind"), QStringLiteral("move") } } };
    QString error;
    ASSERT_TRUE(import::writeLayoutFile(*map, path, &error)) << error.toStdString();
    auto* view = window.findChild<ui::MapView*>();
    const auto status = [](const core::Map& m) {
        return m.sidecar.opsSessions.at(0).toObject().value(QStringLiteral("status")).toString();
    };
    ASSERT_TRUE(window.openFile(path));
    EXPECT_EQ(status(*view->currentMap()), QStringLiteral("running"));
    ASSERT_TRUE(invoke(window, "onSave"));
    ASSERT_TRUE(window.openFile(path));
    EXPECT_EQ(status(*view->currentMap()), QStringLiteral("running"));
    EXPECT_EQ(view->currentMap()->sidecar.opsLog.size(), 1);

    const QString copy = dir.filePath(QStringLiteral("copy.bld-layout"));
    Answers as{ { chooseFile(copy) } };
    bool saved = false;
    as.during([&] { saved = invoke(window, "onSaveAs"); });
    ASSERT_TRUE(saved);
    EXPECT_EQ(status(*import::readLayoutFile(path, dir.path()).map), QStringLiteral("running"));
    const auto made = import::readLayoutFile(copy, dir.path());
    ASSERT_TRUE(made.ok());
    EXPECT_EQ(status(*made.map), QStringLiteral("paused"));
    ASSERT_EQ(made.map->sidecar.opsLog.size(), 2);
    bool stopped = false;
    for (const auto& e : made.map->sidecar.opsLog) {
        const QJsonObject o = e.toObject();
        if (o.value(QStringLiteral("to")).toString() != QStringLiteral("paused")) continue;
        stopped = true;
        EXPECT_EQ(o.value(QStringLiteral("at")).toDouble(), 5000);
        EXPECT_EQ(o.value(QStringLiteral("by")).toString(), QStringLiteral("hana"));
    }
    EXPECT_TRUE(stopped);
    // The copy is what is open now.
    EXPECT_EQ(status(*view->currentMap()), QStringLiteral("paused"));
    EXPECT_FALSE(view->opsLock());

    // A file downloaded from a server while the session ran there is a copy too.
    map->sidecar.opsSessions = running(QStringLiteral("L1"));
    ASSERT_TRUE(import::writeLayoutFile(*map, path, &error)) << error.toStdString();
    ASSERT_TRUE(window.openFile(path));
    EXPECT_EQ(status(*view->currentMap()), QStringLiteral("paused"));
}

// Save As where the .bbm is written and what goes beside it isn't: the copy
// is what is open (and unsaved), so its session is paused. Where nothing was
// written, the layout that was open still is, its session running.
TEST(SessionCopies, ACopySavedWithAProblemIsPausedAndOneNotSavedChangesNothing) {
    QTemporaryDir dir;
    parts::PartsLibrary parts;
    ui::MainWindow window(parts);
    const QString path = dir.filePath(QStringLiteral("club.bld-layout"));
    auto map = saveload::readBbm(QStringLiteral(BLD_BBM_CORPUS_DIR "/tight-corner.bbm")).map;
    ASSERT_TRUE(map);
    map->sidecar.opsSessions = QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("os-1") },
                                                        { QStringLiteral("status"), QStringLiteral("running") },
                                                        { QStringLiteral("host"), QStringLiteral("hana") },
                                                        { QStringLiteral("layout"), QString() },
                                                        { QStringLiteral("startedAt"), 1000 } } };
    QString error;
    ASSERT_TRUE(import::writeLayoutFile(*map, path, &error)) << error.toStdString();
    ASSERT_TRUE(window.openFile(path));
    auto* view = window.findChild<ui::MapView*>();
    const auto status = [view] {
        return view->currentMap()->sidecar.opsSessions.at(0).toObject().value(QStringLiteral("status")).toString();
    };
    const auto saveAs = [&window](std::vector<std::function<void(QWidget*)>> steps) {
        Answers as{ std::move(steps) };
        bool saved = true;
        as.during([&] { saved = invoke(window, "onSaveAs"); });
        EXPECT_EQ(as.unexpected, 0);
        return saved;
    };
    // A folder comes in the way of the file itself, once its name is picked.
    const QString blocked = dir.filePath(QStringLiteral("blocked.ldr"));
    EXPECT_FALSE(saveAs({ chooseFile(blocked),
                          [&](QWidget* w) {
                              EXPECT_TRUE(QDir().mkpath(blocked + QStringLiteral("/in the way")));
                              click(QStringLiteral("Yes"))(w);
                          },
                          click(QStringLiteral("OK")) }));
    EXPECT_TRUE(window.windowTitle().startsWith(QStringLiteral("club.bld-layout"))) << window.windowTitle().toStdString();
    EXPECT_EQ(status(), QStringLiteral("running"));
    EXPECT_TRUE(view->opsLock());
    // And one in the way of the file beside it.
    const QString copy = dir.filePath(QStringLiteral("copy.bbm"));
    ASSERT_TRUE(QDir().mkpath(saveload::sidecarPathFor(copy) + QStringLiteral("/in the way")));
    EXPECT_FALSE(saveAs({ chooseFile(copy), click(QStringLiteral("OK")) }));
    EXPECT_TRUE(window.windowTitle().startsWith(QStringLiteral("copy.bbm *"))) << window.windowTitle().toStdString();
    EXPECT_EQ(status(), QStringLiteral("paused"));
    EXPECT_FALSE(view->opsLock());
    EXPECT_FALSE(view->undoStack()->isClean());
}
