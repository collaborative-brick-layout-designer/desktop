// The menus' dialogs, the settings and the panels in languages with longer
// words (and in Japanese): no label, button or box is cut off, and every
// dialog fits a small laptop's screen. BLD_LANG_SHOTS=<dir> also saves a
// picture of each, to look at (QT_SCALE_FACTOR=2 for a high-DPI screen).

#include "core/Map.h"
#include "parts/PartsLibrary.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/SettingsDialog.h"
#include "ui/UpdateCheck.h"
#include "ui/theme/AppPrefs.h"
#include "ui/tours/Tours.h"

#include <gtest/gtest.h>

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDir>
#include <QDockWidget>
#include <QFileDialog>
#include <QGroupBox>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>
#include <QTranslator>
#include <QUndoStack>

using namespace bld;

namespace {

parts::PartsLibrary& library() {
    static parts::PartsLibrary* lib = [] {
        auto* l = new parts::PartsLibrary;
        l->addSearchPath(QStringLiteral(BLD_PARTS_LIBRARY_ROOT));
        l->scan();
        return l;
    }();
    return *lib;
}

// The controls in `root` whose words don't fit.
QStringList cutOff(QWidget* root) {
    QStringList out;
    const auto widgets = root->findChildren<QWidget*>();
    for (QWidget* w : widgets) {
        if (!w->isVisibleTo(root) || w->width() <= 0) continue;
        // Words out of sight to the right, or a box too small to read what's in it.
        if (auto* s = qobject_cast<QScrollArea*>(w); s && s->widget() && s->horizontalScrollBar()->maximum() > 0) {
            QStringList wide;
            for (const QWidget* c : s->widget()->findChildren<QWidget*>())
                if (c->isVisibleTo(root) && c->mapTo(s->widget(), QPoint()).x() + c->minimumSizeHint().width() > s->viewport()->width())
                    wide << QStringLiteral("%1#%2 (%3 px from %4)").arg(QLatin1String(c->metaObject()->className()), c->objectName())
                                .arg(c->minimumSizeHint().width()).arg(c->mapTo(s->widget(), QPoint()).x());
            out << QStringLiteral("%1 px more than the %2 px across: %3").arg(s->horizontalScrollBar()->maximum()).arg(s->viewport()->width()).arg(wide.join(QStringLiteral(", ")));
        }
        if (auto* e = qobject_cast<QLineEdit*>(w); e && e->width() < 60 && !qobject_cast<QAbstractSpinBox*>(e->parentWidget())) out << QStringLiteral("a %1 px box: %2").arg(e->width()).arg(e->accessibleName());
        QString text;
        bool cut = false;
        if (auto* l = qobject_cast<QLabel*>(w)) {
            text = l->text();
            // A pixel or two of rounding isn't a cut.
            cut = l->wordWrap() ? l->height() + 2 < l->heightForWidth(l->width()) : l->width() + 2 < l->sizeHint().width();
        } else if (auto* b = qobject_cast<QAbstractButton*>(w); b && (qobject_cast<QPushButton*>(b) || qobject_cast<QCheckBox*>(b) || qobject_cast<QRadioButton*>(b))) {
            text = b->text();
            cut = b->width() + 2 < b->sizeHint().width();
        } else if (auto* c = qobject_cast<QComboBox*>(w)) {
            text = c->currentText();
            cut = !c->isEditable() && c->fontMetrics().horizontalAdvance(text) + 20 > c->width();
        }
        if (cut && !text.trimmed().isEmpty())
            out << QStringLiteral("%1#%2 \"%3\" (%4 px)").arg(QLatin1String(w->metaObject()->className()), w->objectName(), text.left(70)).arg(w->width());
    }
    return out;
}

// The actions of a window's menus, in order: the same order in every language.
QList<QAction*> menuActions(ui::MainWindow& w) {
    QList<QAction*> out;
    QList<QMenu*> menus;
    for (QAction* top : w.menuBar()->actions())
        if (top->menu()) menus << top->menu();
    for (int i = 0; i < menus.size(); ++i)
        for (QAction* a : menus[i]->actions()) {
            if (a->menu()) menus << a->menu();
            out << a;
        }
    return out;
}

class LanguageFit : public ::testing::TestWithParam<const char*> {};

} // namespace

TEST_P(LanguageFit, NothingIsCutOff) {
#ifndef Q_OS_LINUX
    GTEST_SKIP() << "measured in the Linux build's style and fonts, the same on every run";
#endif
    QStandardPaths::setTestModeEnabled(true);
    ui::UpdateCheck::setCheckAtStartupEnabled(false);
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    // The names in English first, to know what each is.
    QStringList names;
    {
        ui::MainWindow english(library());
        // (The same file open in both: Open Recent lists it.)
        ASSERT_TRUE(english.openFile(QStringLiteral(BLD_BBM_CORPUS_DIR "/tight-corner.bbm")));
        for (QAction* a : menuActions(english)) names << QString(a->text()).remove(QLatin1Char('&'));
    }
    const QString lang = QLatin1String(GetParam());
    QTranslator translator;
    if (!translator.load(QStringLiteral("bld_") + lang, QStringLiteral(BLD_BINARY_DIR))) GTEST_SKIP() << "no translations built";
    QCoreApplication::installTranslator(&translator);
    const QString shots = qEnvironmentVariable("BLD_LANG_SHOTS");
    if (!shots.isEmpty()) QDir().mkpath(shots);
    QStringList report;
    const auto look = [&](QWidget* w, const QString& what) {
        // (The test's own screen is only 800 wide: Settings as on a small laptop's.)
        if (qobject_cast<ui::SettingsDialog*>(w)) w->resize(940, 720);
        QTest::qWait(30);
        const QStringList cut = cutOff(w);
        if (!cut.isEmpty()) report << what + QStringLiteral(":\n  ") + cut.join(QStringLiteral("\n  "));
        if (!shots.isEmpty())
            w->grab().save(QStringLiteral("%1/%2-%3.png").arg(shots, lang, QString(what).replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9]+")), QStringLiteral("-"))));
    };
    {
        ui::MainWindow w(library());
        w.resize(1366, 768);
        w.show();
        ASSERT_TRUE(w.openFile(QStringLiteral(BLD_BBM_CORPUS_DIR "/tight-corner.bbm")));
        w.findChild<ui::MapView*>()->selectAll();
        const auto actions = menuActions(w);
        ASSERT_EQ(actions.size(), names.size());
        QString current;
        QTimer watch;
        QObject::connect(&watch, &QTimer::timeout, [&] {
            QWidget* m = QApplication::activeModalWidget();
            if (!m) return;
            watch.stop();
            if (!qobject_cast<QFileDialog*>(m) && !qobject_cast<QColorDialog*>(m) && !m->inherits("QAbstractPrintDialog")) {
                const QSize screen(1366, 800);
                if (m->height() > screen.height() || m->width() > screen.width())
                    report << current + QStringLiteral(": %1 x %2 is more than a small screen").arg(m->width()).arg(m->height());
                look(m, current);
            }
            if (auto* d = qobject_cast<QDialog*>(m)) d->reject();
            else m->close();
            watch.start();
        });
        watch.start(30);
        const QStringList skip{ QStringLiteral("erver"), QStringLiteral("Get More"), QStringLiteral("Open…"), QStringLiteral("Save As"),
                                QStringLiteral("Check for"), QStringLiteral("Print"), QStringLiteral("Tour"), QStringLiteral("Recover") };
        for (int i = 0; i < actions.size(); ++i) {
            if (!names[i].endsWith(QChar(0x2026)) || !actions[i]->isEnabled()) continue;
            if (std::any_of(skip.cbegin(), skip.cend(), [&](const QString& k) { return names[i].contains(k); })) continue;
            current = names[i];
            actions[i]->trigger();
            QApplication::processEvents();
            for (QWidget* t : QApplication::topLevelWidgets())
                if (t != &w && t->isVisible() && !qobject_cast<QMenu*>(t) && !qobject_cast<QDockWidget*>(t)) {
                    if (qobject_cast<QDialog*>(t)) look(t, current);
                    t->close();
                }
        }
        watch.stop();
        // Every panel, one at a time, as wide as it is given on a small screen.
        const auto docks = w.findChildren<QDockWidget*>();
        for (QDockWidget* d : docks) d->hide();
        for (QDockWidget* d : docks) {
            d->show();
            d->raise();
            QTest::qWait(30);
            look(d, QStringLiteral("panel ") + d->objectName());
            if (d->width() > 460) report << QStringLiteral("panel %1 is %2 px wide").arg(d->objectName()).arg(d->width());
            d->hide();
        }
        w.findChild<ui::MapView*>()->undoStack()->setClean();
    }
    {
        ui::theme::PrefsStore store(QStringLiteral("languageFit"));
        ui::SettingsDialog d(store, QString(), {}, nullptr, {}, [] {});
        d.show();
        if (auto* nav = d.findChild<QListWidget*>(QStringLiteral("settingsSections")))
            for (int i = 0; i < nav->count(); ++i) {
                nav->setCurrentRow(i);
                look(&d, QStringLiteral("settings %1").arg(i));
            }
        ui::tours::WelcomeDialog welcome;
        welcome.show();
        look(&welcome, QStringLiteral("welcome"));
    }
    QCoreApplication::removeTranslator(&translator);
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, false);
    QStandardPaths::setTestModeEnabled(false);
    EXPECT_TRUE(report.isEmpty()) << report.join(QLatin1Char('\n')).toStdString();
}

INSTANTIATE_TEST_SUITE_P(Languages, LanguageFit, ::testing::Values("de", "nl", "pt", "ja"),
                         [](const auto& i) { return std::string(i.param); });
