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
    list = new QListWidget(this);
    list->setObjectName("listBonsaiAddresses");
    btnNew = new QPushButton(tr("New Bonsai address"), this);
    btnNew->setObjectName("btnBonsaiNewAddr");
    auto* note = new QLabel(tr("Bonsai coins are shown here. This wallet does not spend them."), this);
    note->setWordWrap(true);
    layout->addWidget(status);
    layout->addWidget(btnNew);
    layout->addWidget(current);
    layout->addWidget(list, 1);
    layout->addWidget(note);

    QObject::connect(btnNew, &QPushButton::clicked, this, [this]() {
        if (rpc == nullptr || rpc->getFeatureGate() == nullptr || !rpc->getFeatureGate()->isActive(FeatureGate::BONSAI))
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

void BonsaiTab::refresh() {
    const bool on = rpc != nullptr && rpc->getFeatureGate() != nullptr && rpc->getFeatureGate()->isActive(FeatureGate::BONSAI);
    btnNew->setEnabled(on);
    if (rpc == nullptr || rpc->getFeatureGate() == nullptr) {
        status->setText(tr("The wallet has not yet learned whether Bonsai is on."));
        return;
    }
    status->setText(on ? tr("Bonsai is on. You can receive to a Bonsai address.")
                       : tr("Bonsai is off on this node."));

    list->clear();
    if (rpc->getModel() == nullptr) return;
    const auto balances = rpc->getModel()->getAllBalances();
    for (auto it = balances.constBegin(); it != balances.constEnd(); ++it) {
        if (!Settings::isBonsaiAddress(it.key())) continue;
        list->addItem(it.key() + "  " + Settings::getZECDisplayFormat(it.value()));
    }
}
