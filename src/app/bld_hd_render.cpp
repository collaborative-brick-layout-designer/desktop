// Makes 32 px/stud pictures for an old 8 px/stud part library from the LDraw
// library, checks them against the old ones and writes a review page. A tool
// for whoever maintains the libraries, not part of the app: it isn't installed
// or packaged. See scripts/hd-parts/README.md.

#include "app/hdrender/HdRender.h"

#include <QCommandLineParser>
#include <QGuiApplication>

#include <cstdio>

int main(int argc, char** argv) {
    using namespace bld::hdrender;
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    const QGuiApplication app(argc, argv);

    QCommandLineParser cli;
    cli.setApplicationDescription(QStringLiteral("Draws 32 px/stud pictures for BlueBrick parts from the LDraw library."));
    cli.addHelpOption();
    const QCommandLineOption library(QStringLiteral("library"), QStringLiteral("Part library to read; never changed."), QStringLiteral("folder"));
    const QCommandLineOption ldraw(QStringLiteral("ldraw"), QStringLiteral("LDraw library (the folder with LDConfig.ldr)."), QStringLiteral("folder"));
    const QCommandLineOption stl(QStringLiteral("stl"), QStringLiteral("Folder with the overrides' STL files; never changed."), QStringLiteral("folder"));
    const QCommandLineOption models(QStringLiteral("models"), QStringLiteral("Folder with the overrides' models of sets; never changed."), QStringLiteral("folder"));
    const QCommandLineOption svg(QStringLiteral("svg"), QStringLiteral("Folder with drawings, <folder>/<part>.svg; never changed."), QStringLiteral("folder"));
    const QCommandLineOption overrides(QStringLiteral("overrides"), QStringLiteral("Aliases, sleepers and skips."), QStringLiteral("file"));
    const QCommandLineOption out(QStringLiteral("out"), QStringLiteral("Folder to write to, outside the libraries."), QStringLiteral("folder"));
    const QCommandLineOption folder(QStringLiteral("folder"), QStringLiteral("Only this folder of the library (can be repeated)."), QStringLiteral("name"));
    const QCommandLineOption part(QStringLiteral("part"), QStringLiteral("Only this part, e.g. 2865.8 (can be repeated)."), QStringLiteral("key"));
    const QCommandLineOption check(QStringLiteral("check"), QStringLiteral("Compare every new picture with the old one."));
    cli.addOptions({ library, ldraw, stl, models, svg, overrides, out, folder, part, check });
    cli.process(app);
    if (!cli.isSet(library) || !cli.isSet(ldraw) || !cli.isSet(out)) {
        std::fprintf(stderr, "--library, --ldraw and --out are needed; see --help\n");
        return 1;
    }

    Options options;
    options.library = cli.value(library);
    options.ldraw = cli.value(ldraw);
    options.stl = cli.value(stl);
    options.models = cli.value(models);
    options.svg = cli.value(svg);
    options.overrides = cli.value(overrides);
    options.out = cli.value(out);
    options.folders = cli.values(folder);
    options.parts = cli.values(part);
    options.check = cli.isSet(check);
    const Report report = run(options);

    int failing = 0;
    for (const PartResult& p : report.parts) {
        const bool skipped = p.status == Status::Skipped;
        if (!skipped && !p.reasons.isEmpty()) ++failing;
        if (!p.reasons.isEmpty())
            std::printf("%s %s/%s: %s\n", skipped ? "skipped" : "FAILED ", qUtf8Printable(p.folder), qUtf8Printable(p.key),
                        qUtf8Printable(p.reasons.join(QStringLiteral("; "))));
    }
    for (auto it = report.skippedFolders.cbegin(); it != report.skippedFolders.cend(); ++it)
        std::printf("skipped %s/: %s\n", qUtf8Printable(it.key()), qUtf8Printable(it.value()));
    if (!report.error.isEmpty()) {
        std::fprintf(stderr, "%s\n", qUtf8Printable(report.error));
        return 2;
    }
    std::printf("%d drawn, %d failing, %d skipped (%s)\n", report.count(Status::Rendered), failing, report.count(Status::Skipped),
                qUtf8Printable(report.ldrawVersion));
    return failing > 0 ? 3 : 0;
}
