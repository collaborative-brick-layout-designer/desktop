#include "ImportLookBox.h"

#include "BackgroundTask.h"
#include "ImportPipeline.h"
#include "help/HelpButton.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSettings>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace bld::ui {

namespace {
const QString kOutlinesKey = QStringLiteral("import/studOutlines");
const QString kShadingKey = QStringLiteral("import/heightShading");
}  // namespace

ImportLookBox::ImportLookBox(QWidget* parent) : QWidget(parent) {
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(2);
    auto* row = new QHBoxLayout;
    row->setSpacing(16);
    column->addLayout(row);
    outlines_ = new QCheckBox(tr("Stronger stud outlines"), this);
    outlines_->setObjectName(QStringLiteral("studOutlines"));
    outlines_->setToolTip(tr("Draw a clear ring around every stud, so studs still show when you zoom out"));
    row->addWidget(help::withHelp(outlines_, QStringLiteral("import.studOutlines"), this));
    shading_ = new QCheckBox(tr("Shading for height"), this);
    shading_->setObjectName(QStringLiteral("heightShading"));
    shading_->setToolTip(tr("Darker slopes, soft shadows at drops, and a little lighter where the model is higher"));
    row->addWidget(help::withHelp(shading_, QStringLiteral("import.heightShading"), this));
    row->addStretch(1);
    why_ = new QLabel(this);
    why_->setObjectName(QStringLiteral("lookNote"));
    why_->setWordWrap(true);
    why_->hide();
    column->addWidget(why_);
    connect(outlines_, &QCheckBox::toggled, this, &ImportLookBox::changed);
    connect(shading_, &QCheckBox::toggled, this, &ImportLookBox::changed);
}

import::ImportLook ImportLookBox::remembered() {
    const QSettings s;
    return { s.value(kOutlinesKey, false).toBool(), s.value(kShadingKey, false).toBool() };
}

void ImportLookBox::remember() const {
    QSettings s;
    if (outlines_->isEnabled()) s.setValue(kOutlinesKey, outlines_->isChecked());
    if (shading_->isEnabled()) s.setValue(kShadingKey, shading_->isChecked());
}

void ImportLookBox::showFor(const PreparedPart& part) {
    outlines_->setEnabled(whyNoLook(part).isEmpty());
    const QString why = whyNoShading(part);
    shading_->setEnabled(why.isEmpty());
    setLook(part.look);
    why_->setText(why);
    why_->setVisible(!why.isEmpty());
}

void ImportLookBox::setKept(const PreparedPart& part, import::ImportLook look) {
    showFor(part);
    const import::ImportLook lost = missingLook(part, look);
    if (!lost.any()) return;
    why_->setText(tr("This part had it, and saving it now takes it away: %1.").arg(names(lost)) + QLatin1Char(' ') + why_->text());
}

void ImportLookBox::setLook(import::ImportLook look) {
    const QSignalBlocker a(outlines_), b(shading_);
    outlines_->setChecked(look.studOutlines);
    shading_->setChecked(look.heightShading);
}

import::ImportLook ImportLookBox::look() const { return { outlines_->isChecked(), shading_->isChecked() }; }

QString ImportLookBox::names(import::ImportLook look) {
    QStringList on;
    if (look.studOutlines) on << tr("Stronger stud outlines");
    if (look.heightShading) on << tr("Shading for height");
    return on.join(QStringLiteral(", "));
}

bool redrawWithLook(QWidget* parent, PreparedPart& part, import::ImportLook look) {
    // Most take a moment: no progress window that only flashes by.
    constexpr qint64 kQuickPixels = 2'500'000;
    constexpr size_t kQuickShapes = 500'000;
    const bool quick = qint64(part.drawnSize.width()) * part.drawnSize.height() <= kQuickPixels && part.lookSource
                       && part.lookSource->mesh.tris.size() + part.lookSource->mesh.edges.size() <= kQuickShapes;
    return setImportLook(part, look, [&](const QString& label, const std::function<void(CancelToken&)>& work) {
        if (!quick) return runBackground(parent, label, work);
        CancelToken token;
        work(token);
        return true;
    });
}

}  // namespace bld::ui
