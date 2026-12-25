// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#ifndef MULTISIGTAB_H
#define MULTISIGTAB_H

#include "precompiled.h"
#include "multisig.h"

class FeatureGate;
class QRCodeLabel;
class QTableWidget;
class QTabWidget;
namespace Ui { class MultisigCreate; class MultisigSpend; }

// The shared addresses (k of n): their list, making and joining one, and paying from one together with
// the other co-signers. docs/multisig.md describes the steps.
//
// Everything about a payment that is shown comes from the node's pqmultisig_decode of the very file
// that is signed, never from text beside it. `current` holds the file and its description together.
class MultisigTab : public QWidget {
    Q_OBJECT

public:
    explicit MultisigTab(QWidget* parent = nullptr);
    ~MultisigTab();

    void setTransport(Multisig::Client::Transport t);
    void setFeatureGate(FeatureGate* g);        // the gate has to outlive this object, or be set to null

    // A new connection: another node, perhaps another wallet. An open payment stays, because its newest
    // signatures may not be saved, but it is checked again before anything can be done with it.
    void onConnected();
    // At every refresh of the wallet, after the gate has taken getblockchaininfo
    void refresh();
    // Shared addresses are scheduled or active on this network, or this wallet has one. Empty: not known yet.
    std::optional<bool> shouldShow() const;

    const QList<Multisig::Account>& accounts() const { return accountList; }

    // Dialogs, replaced in the tests
    std::function<bool(const QString& title, const QString& text)>            confirmFn;
    std::function<QStringList(const QString& title, const QString& filter)>   openFn;
    std::function<QString(const QString& title, const QString& name, const QString& filter)> saveFn;

signals:
    void shownChanged();                        // shouldShow() may answer something else
    // pqmultisig_import with a rescan is on its way, and has ended or its answer is not waited for any longer
    // (a new connection). Each start has exactly one end. On a node that rescans inside the call
    // the wallet's other calls have to wait (Controller::beginSyncRescan, endSyncRescan).
    void rescanStarted(const QString& what);
    void rescanEnded();

private:
    using json = nlohmann::json;

    // One part of the screen that waits for one answer at a time. A reply to an earlier generation is dropped.
    struct Flow {
        QLabel* status = nullptr;
        bool    busy   = false;
        int     gen    = 0;
        bool    rescan = false;     // rescanStarted is sent, rescanEnded is not
    };
    void run(Flow& flow, const char* method, const json& params, const std::function<void(const json&)>& ok,
             const std::function<void(const QString& message, int code)>& failed = nullptr, int waitMs = 120000);
    void restart(Flow& flow);
    void endRescan(Flow& flow);
    void say(Flow& flow, const QString& text, bool isError = false);

    QString network() const;
    int     tip() const;
    bool    active() const;
    const Multisig::Account* accountOf(const QString& address) const;
    bool    writeFile(Flow& flow, const QString& path, const QByteArray& data);
    std::optional<QByteArray> readFile(const QString& path, qint64 limit, QString* why) const;
    void    updateAll();

    // The list
    void setupList();
    void takeList(const json& reply);
    void showList();
    void saveAccountFile();

    // Making and joining
    void setupCreate();
    void updateCreate();
    void newKey();
    void addKeys(const QString& text);
    void askHolders();                          // for each co-signer that the connected node was not asked about
    void resetMade();
    void make();
    void saveRecord();
    void importRecord(Flow& flow, const Multisig::Record& r, const QString& label, bool rescan, int height,
                      const std::function<void(const QStringList& mykeys)>& ok);
    void loadRecord();
    void askJoinHolder(int index);
    void join();

    // Paying
    void setupSpend();
    void updateSpend();
    void newPayment();
    struct File { QString name, text; };
    void openFiles(QList<File> files);          // one after the other; a refusal stops, except of a file with an invalid signature
    void addFile(const File& file, const std::function<void()>& next);
    void take(const QString& container, const Multisig::Description& d, bool unsaved);
    std::optional<Multisig::Description> describe(const json& reply, QString* why) const;
    void showReview();
    QString signRefusal() const;                // why the sign button is off; empty when it is on
    QString sendRefusal() const;
    void sign();
    void send();
    void recheck();
    void closePayment();
    void savePayment();

    FeatureGate*        gate = nullptr;
    Multisig::Client*   client;
    QTabWidget*         pages;
    QLabel*             banner;

    QList<Multisig::Account> accountList;
    bool                listed = false;         // the node has answered pqmultisig_list
    bool                listOdd = false;        // a row could not be read
    bool                unsupported = false;    // the node has no pqmultisig_list
    QString             listNetwork;            // the network the list was read on
    Flow                listFlow;
    QTableWidget*       tblAccounts;
    QLabel*             lblSum;
    QPushButton*        btnSaveAccount;
    QPushButton*        btnCopyAccount;

    Ui::MultisigCreate* createUi;
    Flow                createFlow, joinFlow;
    struct Seat { QString address, holder; bool asked = false; };   // asked: the connected node was asked who holds it
    QList<Seat>         seats;
    int                 connections = 0;        // counts the new connections: an answer of an earlier one is dropped
    std::optional<Multisig::Record> made;       // the address made, before and after it is saved
    bool                madeSaved = false;      // its file is written and the wallet has it: only now it is shown
    std::optional<Multisig::Record> joining;
    QStringList         joinMine;
    bool                joinAsked = false;      // the node has answered for each of its keys
    QRCodeLabel*        qr;

    Ui::MultisigSpend*  spendUi;
    Flow                payFlow, reviewFlow;
    QString             payFrom;                // the address chosen to pay from
    struct Current {
        QString                 container;
        Multisig::Description   d;
        bool                    unsaved = false;
        QString                 sentTxid;
        // The connection is new, or the node described it in another way: not signed or sent before the node
        // describes it again as it is shown
        bool                    recheck = false;
        bool                    sending = false;        // pqmultisig_finalize is on its way
        bool                    maybeSent = false;      // an earlier one ended without a clear answer
    };
    std::optional<Current> current;
};

#endif // MULTISIGTAB_H
