// A set you made (Save Selection as Set, in one of your parts folders) can be
// renamed and deleted from its menu in the Parts panel, and the panel shows
// the change at once. Sets in the bundled library or from a server can't.

#include "ui/ConfirmDialog.h"
#include "ui/PartsBrowser.h"
#include "ui/SaveSetDialog.h"
#include "parts/PartsLibrary.h"

#include <gtest/gtest.h>

#include <QAbstractButton>
#include <QAction>
#include <QCheckBox>
#include <QLineEdit>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>

#include <functional>

using namespace bld;

namespace {

void writeFile(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(data);
}

// A plate, and a set of two of them named `name`, in `dir`.
void writeSet(const QString& dir, const QString& stem, const QByteArray& name) {
    writeFile(dir + QStringLiteral("/PLATE.xml"), "<part><Description><en>Plate</en></Description></part>");
    QImage img(16, 16, QImage::Format_ARGB32);
    img.fill(Qt::gray);
    ASSERT_TRUE(img.save(dir + QStringLiteral("/PLATE.png"), "PNG"));
    writeFile(dir + QLatin1Char('/') + stem + QStringLiteral(".set.xml"),
              "<?xml version=\"1.0\"?>\n<group>\n\t<Description>\n\t\t<en>" + name + "</en>\n\t</Description>\n"
              "\t<SubPartList>\n"
              "\t\t<SubPart id=\"PLATE\"><position><x>0</x><y>0</y></position><angle>0</angle></SubPart>\n"
              "\t\t<SubPart id=\"PLATE\"><position><x>2</x><y>0</y></position><angle>0</angle></SubPart>\n"
              "\t</SubPartList>\n</group>\n");
}

class OwnSets : public ::testing::Test {
protected:
    void SetUp() override {
        mine_ = root_.path() + QStringLiteral("/My parts");
        bundled_ = root_.path() + QStringLiteral("/bundled");
        writeSet(mine_, QStringLiteral("Yard"), "Yard");
        writeSet(bundled_, QStringLiteral("Depot"), "Depot");
        scan();
        browser_ = std::make_unique<ui::PartsBrowser>(lib_);
        browser_->setOwnPartsRoots([this] { return QStringList{ mine_ }; });
        // As MainWindow does: read the parts again, then the panel.
        QObject::connect(browser_.get(), &ui::PartsBrowser::ownSetsChanged, [this] {
            scan();
            browser_->rebuild();
        });
        browser_->rebuild();
    }
    void scan() {
        lib_.clear();
        lib_.addSearchPath(bundled_);
        lib_.addSearchPath(mine_);
        lib_.scan();
    }
    QListWidgetItem* item(const QString& key) {
        for (int i = 0; i < browser_->grid()->count(); ++i)
            if (browser_->grid()->item(i)->data(Qt::UserRole + 1).toString().compare(key, Qt::CaseInsensitive) == 0)
                return browser_->grid()->item(i);
        return nullptr;
    }
    // Right-click `key` in the panel: the menu's item names, and `pick` triggered when given.
    QStringList menu(const QString& key, const QString& pick = {}) {
        browser_->showPart(key);
        QListWidgetItem* it = item(key);
        EXPECT_TRUE(it) << key.toStdString();
        if (!it) return {};
        QStringList names;
        QTimer t;
        QObject::connect(&t, &QTimer::timeout, [&] {
            auto* m = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!m) return;
            t.stop();
            QAction* chosen = nullptr;
            for (QAction* a : m->actions()) {
                if (!a->objectName().isEmpty()) names << a->objectName();
                if (!pick.isEmpty() && a->objectName() == pick) chosen = a;
            }
            m->close();
            if (chosen) chosen->trigger();
        });
        t.start(20);
        emit browser_->grid()->customContextMenuRequested(browser_->grid()->visualItemRect(it).center());
        return names;
    }
    // Answers the next confirmation: Delete when `yes`, else Cancel. Returns what it said.
    void answerConfirm(bool yes, QString* body) {
        QTimer::singleShot(50, [yes, body] {
            auto* d = qobject_cast<ui::ConfirmDialog*>(QApplication::activeModalWidget());
            if (!d) return;
            *body = d->bodyText();
            (yes ? d->confirmButton() : d->cancelButton())->click();
        });
    }
    // The same, first reading its "Also …" box (empty when hidden, and
    // whether it was ticked), then setting it to `tick` and saying Delete.
    void answerConfirmWithOption(bool tick, QString* option, bool* ticked) {
        QTimer::singleShot(50, [tick, option, ticked] {
            auto* d = qobject_cast<ui::ConfirmDialog*>(QApplication::activeModalWidget());
            if (!d) return;
            *option = d->optionBox()->isHidden() ? QString() : d->optionBox()->text();
            *ticked = d->optionBox()->isChecked();
            d->optionBox()->setChecked(tick);
            d->confirmButton()->click();
        });
    }

    QTemporaryDir root_;
    QString mine_, bundled_;
    parts::PartsLibrary lib_;
    std::unique_ptr<ui::PartsBrowser> browser_;
};

QString setName(parts::PartsLibrary& lib, const QString& key) {
    const auto meta = lib.metadata(key);
    if (!meta) return {};
    for (const auto& d : meta->descriptions)
        if (d.language == QLatin1String("en")) return d.text;
    return {};
}

}  // namespace

TEST_F(OwnSets, OnlyYourOwnSetsCanBeRenamedOrDeleted) {
    EXPECT_TRUE(browser_->isOwnSet(QStringLiteral("Yard")));
    EXPECT_FALSE(browser_->isOwnSet(QStringLiteral("Depot")));  // not in your folders
    EXPECT_FALSE(browser_->isOwnSet(QStringLiteral("PLATE")));  // a part, not a set
    const QStringList yours = menu(QStringLiteral("Yard"));
    EXPECT_TRUE(yours.contains(QStringLiteral("act.set.rename")));
    EXPECT_TRUE(yours.contains(QStringLiteral("act.set.delete")));
    const QStringList bundled = menu(QStringLiteral("Depot"));
    EXPECT_FALSE(bundled.contains(QStringLiteral("act.set.rename")));
    EXPECT_FALSE(bundled.contains(QStringLiteral("act.set.delete")));
}

TEST_F(OwnSets, RenameChangesItsNameAndKeepsItsPartNumber) {
    QString asked;
    browser_->runRenameSetDialog = [&](ui::RenameSetDialog& d) {
        asked = d.nameEdit()->text();
        EXPECT_TRUE(d.serverBox()->isHidden());  // on no server
        d.nameEdit()->setText(QStringLiteral(" Big yard "));
        return true;
    };
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.rename"));
    EXPECT_EQ(asked, QStringLiteral("Yard"));
    // Same file and number, so layouts that use it are unchanged; the panel shows the new name at once.
    EXPECT_TRUE(QFile::exists(mine_ + QStringLiteral("/Yard.set.xml")));
    EXPECT_EQ(setName(lib_, QStringLiteral("Yard")), QStringLiteral("Big yard"));
    ASSERT_TRUE(item(QStringLiteral("Yard")));
    EXPECT_EQ(item(QStringLiteral("Yard"))->text(), QStringLiteral("Big yard"));

    // Cancelled: nothing changes.
    browser_->runRenameSetDialog = [](ui::RenameSetDialog& d) {
        d.nameEdit()->setText(QStringLiteral("Not this"));
        return false;
    };
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.rename"));
    EXPECT_EQ(setName(lib_, QStringLiteral("Yard")), QStringLiteral("Big yard"));
}

TEST_F(OwnSets, DeleteAsksWithTheSetWordingThenRemovesIt) {
    QString body;
    answerConfirm(false, &body);
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.delete"));
    EXPECT_TRUE(body.contains(QStringLiteral("Layouts that use it keep the parts it put down."))) << body.toStdString();
    EXPECT_TRUE(QFile::exists(mine_ + QStringLiteral("/Yard.set.xml")));
    EXPECT_TRUE(item(QStringLiteral("Yard")));

    answerConfirm(true, &body);
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.delete"));
    EXPECT_FALSE(QFile::exists(mine_ + QStringLiteral("/Yard.set.xml")));
    // Gone from the panel at once; its parts stay.
    EXPECT_FALSE(lib_.metadata(QStringLiteral("Yard")));
    EXPECT_FALSE(item(QStringLiteral("Yard")));
    EXPECT_TRUE(QFile::exists(mine_ + QStringLiteral("/PLATE.xml")));
}

// The set is on a server too (matched by its number): Rename set… offers
// "Also rename it on <server>", ticked, and renames it there as well;
// unticked, only here. Delete set… says it's still there.
TEST_F(OwnSets, ASetOnAServerTooCanBeRenamedThereAndSaysWhenItsStillThere) {
    QStringList lookedFor, renamedThere;
    int stillThere = 0;
    browser_->findServerSet = [&](const QString& key, std::function<void(const ui::ServerSetCopy&)> found) {
        lookedFor << key;
        ui::ServerSetCopy copy;
        copy.serverLabel = QStringLiteral("Club server");
        copy.rename = [&](const QString& name) { renamedThere << name; };
        copy.stillThere = [&] { ++stillThere; };
        found(copy);
    };
    QString offered;
    bool ticked = false;
    browser_->runRenameSetDialog = [&](ui::RenameSetDialog& d) {
        offered = d.serverBox()->isHidden() ? QString() : d.serverBox()->text();
        ticked = d.serverBox()->isChecked();
        d.nameEdit()->setText(QStringLiteral("Big yard"));
        return true;
    };
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.rename"));
    ASSERT_EQ(lookedFor.size(), 1);
    EXPECT_EQ(lookedFor.front().compare(QStringLiteral("Yard"), Qt::CaseInsensitive), 0);  // its part number
    EXPECT_EQ(offered, QStringLiteral("Also rename it on Club server"));
    EXPECT_TRUE(ticked);
    EXPECT_EQ(renamedThere, QStringList{ QStringLiteral("Big yard") });
    EXPECT_EQ(setName(lib_, QStringLiteral("Yard")), QStringLiteral("Big yard"));

    // Unticked: renamed here only.
    browser_->runRenameSetDialog = [&](ui::RenameSetDialog& d) {
        d.serverBox()->setChecked(false);
        d.nameEdit()->setText(QStringLiteral("Small yard"));
        return true;
    };
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.rename"));
    EXPECT_EQ(renamedThere, QStringList{ QStringLiteral("Big yard") });
    EXPECT_EQ(setName(lib_, QStringLiteral("Yard")), QStringLiteral("Small yard"));

    // Deleted here: a server that can't delete it for the desktop gets no
    // "Also delete it" box, and it says it's still on the server.
    QString option = QStringLiteral("unread");
    bool optionTicked = false;
    answerConfirmWithOption(true, &option, &optionTicked);
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.delete"));
    EXPECT_TRUE(option.isEmpty()) << option.toStdString();
    EXPECT_FALSE(QFile::exists(mine_ + QStringLiteral("/Yard.set.xml")));
    EXPECT_EQ(stillThere, 1);
}

// A server that lets the desktop delete your parts (deletePartsFromDesktop):
// Delete set… offers "Also delete it from <server>", ticked, and deletes it
// there too; unticked, only here. Neither says it's still there.
TEST_F(OwnSets, DeleteSetAlsoDeletesItFromAServerThatLetsTheDesktop) {
    writeSet(mine_, QStringLiteral("Siding"), "Siding");
    scan();
    browser_->rebuild();
    QStringList deletedThere;
    int stillThere = 0;
    browser_->findServerSet = [&](const QString& key, std::function<void(const ui::ServerSetCopy&)> found) {
        ui::ServerSetCopy copy;
        copy.serverLabel = QStringLiteral("Club server");
        copy.deleteThere = [&deletedThere, key] { deletedThere << key; };
        copy.stillThere = [&] { ++stillThere; };
        found(copy);
    };
    QString option;
    bool ticked = false;
    answerConfirmWithOption(true, &option, &ticked);
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.delete"));
    EXPECT_EQ(option, QStringLiteral("Also delete it from Club server"));
    EXPECT_TRUE(ticked);
    EXPECT_FALSE(QFile::exists(mine_ + QStringLiteral("/Yard.set.xml")));
    EXPECT_FALSE(item(QStringLiteral("Yard")));
    ASSERT_EQ(deletedThere.size(), 1);
    EXPECT_EQ(deletedThere.front().compare(QStringLiteral("Yard"), Qt::CaseInsensitive), 0);
    EXPECT_EQ(stillThere, 0);

    // Unticked: deleted here only, kept there as asked.
    answerConfirmWithOption(false, &option, &ticked);
    menu(QStringLiteral("Siding"), QStringLiteral("act.set.delete"));
    EXPECT_EQ(option, QStringLiteral("Also delete it from Club server"));
    EXPECT_FALSE(QFile::exists(mine_ + QStringLiteral("/Siding.set.xml")));
    EXPECT_EQ(deletedThere.size(), 1);
    EXPECT_EQ(stillThere, 0);
}

// The server answers after the dialog closed: it wasn't offered, so it says
// it's still there (that notice can delete it there, see ServerWindowTest).
TEST_F(OwnSets, ACopyFoundAfterTheDialogClosedSaysItsStillThere) {
    std::function<void(const ui::ServerSetCopy&)> later;
    browser_->findServerSet = [&](const QString&, std::function<void(const ui::ServerSetCopy&)> found) {
        later = found;
    };
    QString option;
    bool ticked = false;
    answerConfirmWithOption(true, &option, &ticked);
    menu(QStringLiteral("Yard"), QStringLiteral("act.set.delete"));
    EXPECT_TRUE(option.isEmpty());
    EXPECT_FALSE(QFile::exists(mine_ + QStringLiteral("/Yard.set.xml")));
    ASSERT_TRUE(later);
    int deletedThere = 0;
    int stillThere = 0;
    ui::ServerSetCopy copy;
    copy.serverLabel = QStringLiteral("Club server");
    copy.deleteThere = [&] { ++deletedThere; };
    copy.stillThere = [&] { ++stillThere; };
    later(copy);
    EXPECT_EQ(deletedThere, 0);
    EXPECT_EQ(stillThere, 1);
}

// One of your imported parts on a server too: Delete imported part… offers
// the same box and deletes it there as well.
TEST_F(OwnSets, AnImportedPartIsDeletedFromTheServerToo) {
    const QString imports = mine_ + QStringLiteral("/imports");
    writeFile(imports + QStringLiteral("/TOWER.xml"),
              "<part><Description><en>Tower</en></Description></part>");
    QImage img(16, 16, QImage::Format_ARGB32);
    img.fill(Qt::gray);
    ASSERT_TRUE(img.save(imports + QStringLiteral("/TOWER.png"), "PNG"));
    scan();
    browser_->rebuild();
    QObject::connect(browser_.get(), &ui::PartsBrowser::partDeleted, [this] {
        scan();
        browser_->rebuild();
    });
    QStringList lookedFor;
    int deletedThere = 0;
    browser_->findServerPart = [&](const QString& key, std::function<void(const ui::ServerSetCopy&)> found) {
        lookedFor << key;
        ui::ServerSetCopy copy;
        copy.serverLabel = QStringLiteral("Club server");
        copy.deleteThere = [&] { ++deletedThere; };
        found(copy);
    };
    QString option;
    bool ticked = false;
    answerConfirmWithOption(true, &option, &ticked);
    const QStringList names = menu(QStringLiteral("TOWER"), QStringLiteral("act.part.delete"));
    EXPECT_TRUE(names.contains(QStringLiteral("act.part.delete")));
    ASSERT_EQ(lookedFor.size(), 1);
    EXPECT_EQ(lookedFor.front().compare(QStringLiteral("TOWER"), Qt::CaseInsensitive), 0);
    EXPECT_EQ(option, QStringLiteral("Also delete it from Club server"));
    EXPECT_TRUE(ticked);
    EXPECT_EQ(deletedThere, 1);
    EXPECT_FALSE(QFile::exists(imports + QStringLiteral("/TOWER.xml")));
    EXPECT_FALSE(item(QStringLiteral("TOWER")));
}

// Deleting a part deletes its own files, not those of parts and sets whose
// name only starts like it ("Loop_v1.5", or a set called "Loop_v1").
TEST_F(OwnSets, DeletingAPartLeavesPartsAndSetsNamedLikeIt) {
    const QString imports = mine_ + QStringLiteral("/imports");
    const QByteArray part = "<part><Description><en>Loop</en></Description></part>";
    writeFile(imports + QStringLiteral("/Loop_v1.xml"), part);
    writeFile(imports + QStringLiteral("/Loop_v1.5.xml"), part);
    writeSet(imports, QStringLiteral("Loop_v1"), "Loop set");
    QImage img(16, 16, QImage::Format_ARGB32);
    img.fill(Qt::gray);
    for (const char* name : { "/Loop_v1.png", "/Loop_v1.5.png" })
        ASSERT_TRUE(img.save(imports + QLatin1String(name), "PNG"));
    // (Only the part goes in this library: a set of the same name would stand in for it.)
    lib_.clear();
    lib_.scanFile(imports + QStringLiteral("/Loop_v1.xml"));
    browser_->rebuild();
    QString option;
    bool ticked = false;
    answerConfirmWithOption(true, &option, &ticked);
    menu(QStringLiteral("Loop_v1"), QStringLiteral("act.part.delete"));
    EXPECT_FALSE(QFile::exists(imports + QStringLiteral("/Loop_v1.xml")));
    EXPECT_FALSE(QFile::exists(imports + QStringLiteral("/Loop_v1.png")));
    EXPECT_TRUE(QFile::exists(imports + QStringLiteral("/Loop_v1.5.xml")));
    EXPECT_TRUE(QFile::exists(imports + QStringLiteral("/Loop_v1.5.png")));
    EXPECT_TRUE(QFile::exists(imports + QStringLiteral("/Loop_v1.set.xml")));
}
