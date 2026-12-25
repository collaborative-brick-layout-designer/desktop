#pragma once

// "HD pictures" in the Download Center: each parts package with its HD pack
// below it, to install, update, switch on or off and remove, and who made
// the pictures. Hidden while there is nothing to show: no pack installed
// and none on offer.

#include "HdPackStore.h"

#include <QGroupBox>
#include <QHash>
#include <QSet>

#include <functional>

class QLabel;
class QPushButton;
class QScrollArea;

namespace bld::ui {

class HdPacksSection : public QGroupBox {
    Q_OBJECT
public:
    struct Hooks {
        // Downloads `url` (at most `max` bytes, with the dialog's progress
        // and Cancel); nothing and a reason when it didn't come.
        std::function<std::optional<QByteArray>(const QUrl& url, qint64 max, const QString& name, QString* error)> download;
        // Asks for the list and calls back when it's here, or with nothing.
        // It doesn't wait: the dialog can be used, or closed, meanwhile.
        std::function<void(const QUrl& url, std::function<void(std::optional<QByteArray>)> done)> fetch;
        // Gets a parts package from the places ticked above; "" or why not.
        std::function<QString(const QString& package)> getPackage;
        // The packages there are now, lower case.
        std::function<QSet<QString>()> packages;
    };
    HdPacksSection(HdPackStore store, QUrl address, Hooks hooks, QWidget* parent = nullptr);

    // Shows what is installed, then asks for the list when there is an address.
    void load();
    // The parts packages may have changed.
    void refresh();
    // No clicks while something downloads.
    void setBusy(bool busy);

signals:
    // The pictures that show may have changed (a pack added, updated,
    // removed, turned on or off).
    void changed();

private:
    void fetchList();
    void getPack(const HdPackOffer& offer, bool withParent);
    void removePack(const parts::HdPack& pack);
    void showDetails(const parts::HdPack& pack);
    void say(const QString& text);

    HdPackStore store_;
    QUrl address_;
    Hooks hooks_;
    QList<HdPackOffer> offers_;
    bool listFailed_ = false;
    QScrollArea* scroll_ = nullptr;
    QWidget* rows_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* again_ = nullptr;
};

}  // namespace bld::ui
