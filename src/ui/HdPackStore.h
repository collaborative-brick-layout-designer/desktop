#pragma once

// The HD packs on this computer (parts/HdPacks.h): installed in
// AppData/hd-packs/<id>/, outside every parts folder, each on or off.
// Also the list of packs to download, <address>/hd-packs.json.

#include "../parts/HdPacks.h"

#include <QCoreApplication>
#include <QList>
#include <QString>
#include <QUrl>

#include <optional>

namespace bld::ui {

// One pack in the list.
struct HdPackOffer {
    QString id, name, parent, version, minDesktop;
    int pictures = 0;
    qint64 size = 0;
    QString sha256;
    QUrl url;
};

class HdPackStore {
    Q_DECLARE_TR_FUNCTIONS(bld::ui::HdPackStore)
public:
    // `root` empty: the app's own folder.
    explicit HdPackStore(QString root = {});

    // Where the list is. BLD_HD_PACKS_URL sets another; one that is no web
    // address ("none") is empty, and then nothing about downloading shows.
    static QUrl listAddress();
    // hd-packs.json as fetched from `base`. Entries this app can't read are left out.
    static std::optional<QList<HdPackOffer>> parseList(const QByteArray& json, const QUrl& base);
    // Whether this app is new enough ("" and an app without a version: yes).
    static bool appCanUse(const QString& minDesktop);

    QString root() const { return root_; }
    QList<parts::HdPack> installed() const { return parts::hd::installed(root_); }
    // The installed ones that are on.
    QList<parts::HdPack> shown() const;

    static bool isOn(const QString& id);
    static void setOn(const QString& id, bool on);

    // Checks the zip against the list's entry and puts it in place whole,
    // over an older version; or says why not, changing nothing. A pack that
    // wasn't there starts on.
    bool install(const QByteArray& zip, const HdPackOffer& offer, QString* error);
    bool remove(const QString& id);

private:
    QString root_;
};

}  // namespace bld::ui
