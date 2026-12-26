#ifndef BONSAITAB_H
#define BONSAITAB_H

#include "precompiled.h"

class Controller;
class FeatureGate;
class QListWidget;

// Bonsai addresses and coins. Shown only while the node reports Bonsai on
// (getblockchaininfo.pqfeatures.bonsai.nextblock). Display and receive only: this page does not spend.
class BonsaiTab : public QWidget {
    Q_OBJECT

public:
    explicit BonsaiTab(QWidget* parent = nullptr);

    void setController(Controller* rpc);
    void refresh();
    // Bonsai is for the test networks only: on while the node reports it on, never on mainnet
    static bool offered(const FeatureGate& gate);
    // The node's signature count of a key (validateaddress pqsignatures): "used of limit", with a warning from half
    static QString signaturesText(const QString& addr, qint64 used, qint64 limit);

private:
    Controller* rpc = nullptr;
    QLabel*     status = nullptr;
    QLabel*     current = nullptr;
    QListWidget* list = nullptr;
    QPushButton* btnNew = nullptr;
    QLabel*     sigs = nullptr;
    int         gen = 0;            // a reply of an earlier refresh is dropped
    void askSignatures(const QStringList& addrs);
};

#endif
