#include "SavePath.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QMessageBox>

#include <algorithm>

namespace bld::ui {

QString withEnding(QWidget* parent, const QString& path, const QString& ending, const QStringList& endings) {
    if (path.isEmpty()
        || std::any_of(endings.begin(), endings.end(),
                       [&](const QString& e) { return path.endsWith(e, Qt::CaseInsensitive); }))
        return path;
    const QString full = path + ending;
    if (QFileInfo::exists(full)
        && QMessageBox::question(parent, QCoreApplication::translate("bld::ui::MainWindow", "Save layout"),
                                 QCoreApplication::translate("bld::ui::MainWindow", "%1 already exists. Replace it?").arg(full))
               != QMessageBox::Yes)
        return {};
    return full;
}

} // namespace bld::ui
