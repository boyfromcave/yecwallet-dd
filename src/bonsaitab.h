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

private:
    Controller* rpc = nullptr;
    QLabel*     status = nullptr;
    QLabel*     current = nullptr;
    QListWidget* list = nullptr;
    QPushButton* btnNew = nullptr;
};

#endif
