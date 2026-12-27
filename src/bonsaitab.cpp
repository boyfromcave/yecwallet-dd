#include "bonsaitab.h"

#include "controller.h"
#include "featuregate.h"
#include "settings.h"

#include <QListWidget>
#include <QVBoxLayout>

BonsaiTab::BonsaiTab(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    status = new QLabel(this);
    status->setObjectName("lblBonsaiStatus");
    status->setWordWrap(true);
    current = new QLabel(this);
    current->setObjectName("lblBonsaiAddress");
    current->setTextInteractionFlags(Qt::TextSelectableByMouse);
    sigs = new QLabel(this);
    sigs->setObjectName("lblBonsaiSignatures");
    sigs->setWordWrap(true);
    list = new QListWidget(this);
    list->setObjectName("listBonsaiAddresses");
    btnNew = new QPushButton(tr("New Bonsai address"), this);
    btnNew->setObjectName("btnBonsaiNewAddr");
    auto* note = new QLabel(tr("Bonsai coins are shown here. This wallet does not spend them."), this);
    note->setWordWrap(true);
    layout->addWidget(status);
    layout->addWidget(btnNew);
    layout->addWidget(current);
    layout->addWidget(sigs);
    layout->addWidget(list, 1);
    layout->addWidget(note);

    QObject::connect(btnNew, &QPushButton::clicked, this, [this]() {
        if (rpc == nullptr || rpc->getFeatureGate() == nullptr || !offered(*rpc->getFeatureGate()))
            return;
        rpc->createNewBonsaiAddr([this](json reply) {
            if (!reply.is_string()) return;
            const QString addr = QString::fromStdString(reply.get<std::string>());
            current->setText(addr);
            refresh();
        });
    });
}

void BonsaiTab::setController(Controller* c) {
    rpc = c;
    refresh();
}

bool BonsaiTab::offered(const FeatureGate& gate) {
    return gate.isActive(FeatureGate::BONSAI) && gate.chain() != "main";
}

QString BonsaiTab::signaturesText(const QString& addr, qint64 used, qint64 limit) {
    QString line = tr("%1: %2 of %3 signatures used").arg(addr).arg(used).arg(limit);
    if (limit > 0 && used * 2 >= limit)
        line += " " + tr("- warning: half or more of this key's signatures are used; move its coins to a new address");
    return line;
}

void BonsaiTab::refresh() {
    ++gen;
    const bool on = rpc != nullptr && rpc->getFeatureGate() != nullptr && offered(*rpc->getFeatureGate());
    btnNew->setEnabled(on);
    if (rpc == nullptr || rpc->getFeatureGate() == nullptr) {
        status->setText(tr("The wallet has not yet learned whether Bonsai is on."));
        return;
    }
    status->setText(on ? tr("Bonsai is on (test networks only). You can receive to a Bonsai address.")
                       : tr("Bonsai is off on this node."));

    list->clear();
    QStringList addrs;
    if (!current->text().isEmpty()) addrs << current->text();
    if (rpc->getModel() != nullptr) {
        const auto balances = rpc->getModel()->getAllBalances();
        for (auto it = balances.constBegin(); it != balances.constEnd(); ++it) {
            if (!Settings::isBonsaiAddress(it.key())) continue;
            list->addItem(it.key() + "  " + Settings::getZECDisplayFormat(it.value()));
            if (!addrs.contains(it.key())) addrs << it.key();
        }
    }
    if (on) askSignatures(addrs);
    else    sigs->clear();
}

// One validateaddress per own Bonsai address; the node answers pqsignatures {used, limit} for a key it holds
void BonsaiTab::askSignatures(const QStringList& addrs) {
    sigs->clear();
    if (addrs.isEmpty()) return;
    auto lines = std::make_shared<QMap<QString, QString>>();
    const int g = gen;
    for (const QString& addr : addrs) {
        rpc->validateAddress(addr, [this, addr, lines, g](json reply) {
            if (g != gen || !reply.is_object()) return;
            const auto it = reply.find("pqsignatures");
            if (it == reply.end() || !it->is_object()) return;
            const auto used = it->find("used"), limit = it->find("limit");
            if (used == it->end() || limit == it->end() || !used->is_number_integer() || !limit->is_number_integer()) return;
            (*lines)[addr] = signaturesText(addr, used->get<qint64>(), limit->get<qint64>());
            sigs->setText(QStringList(lines->values()).join("\n"));
        });
    }
}
