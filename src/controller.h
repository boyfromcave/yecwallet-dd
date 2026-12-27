#ifndef RPCCLIENT_H
#define RPCCLIENT_H

#include "precompiled.h"
#include "multisig.h"

#include "datamodel.h"
#include "balancestablemodel.h"
#include "txtablemodel.h"
#include "ui_mainwindow.h"
#include "mainwindow.h"
#include "zcashdrpc.h"
#include "connection.h"
#include "pqspend.h"

using json = nlohmann::json;

class RescanProgress;
class YellowbackController;
class FeatureGate;

struct WatchedTx {
    QString opid;
    Tx tx;
    std::function<void(QString, QString)> completed;
    std::function<void(QString, QString)> error;
};

struct MigrationStatus {
    bool            available;     // Whether the underlying zcashd supports migration?
    bool            enabled;
    QString         saplingAddress;
    double          unmigrated;
    double          migrated;
    QList<QString>  txids;
};

class Controller
{
public:
    Controller(MainWindow* main);
    ~Controller();

    DataModel* getModel() { return model; }

    Connection* getConnection() { return zrpc->getConnection(); }
    void setConnection(Connection* c);

    void setEZcashd(QProcess* p);
    const QProcess* getEZcashD() { return ezcashd; }

    void refresh(bool force = false);
    // `next` is told whether the wallet has a Yugen address; empty when the node did not list its addresses
    void refreshAddresses(const std::function<void(std::optional<bool>)>& next = nullptr);
    
    void checkForUpdate(bool silent = true);
    void refreshZECPrice();

    void executeStandardUITransaction(Tx tx); 

    // `answered` gets the node's answer to the call itself, before `submitted`
    void executeTransaction(Tx tx, 
        const std::function<void(QString opid)> submitted,
        const std::function<void(QString opid, QString txid)> computed,
        const std::function<void(QString opid, QString errStr)> error,
        const std::function<void(const json&)> answered = nullptr);
    // In the status bar; from a post-quantum address with the fee that the node took, and with what Max or
    // Shield moved, as the node said it
    void showSent(const Tx& tx, const QString& txid, std::optional<double> moved = std::nullopt);

    // ── Post-quantum addresses, apart from the s-addresses of the DataModel ───────────────
    const QList<QString>&   getAllPQAddresses() const { return pqAddresses; }
    const QMap<QString, PqSpend::Coins>& getPQCoins() const { return pqCoins; }
    // The coins of one address, asked of the node now
    void readPQCoins(const QString& addr, const std::function<void(const PqSpend::Coins&)>& cb, const std::function<void(QString)>& err);
    // Of the post-quantum coinbase rule at the next block; empty when not known
    std::optional<int>      getCoinbaseStep() const { return coinbaseStep; }
    PqSpend::Actions        pqActions(const QString& addr);
    // Sapling takes no more deposits from the next block on
    bool                    isSaplingClosed() const;

    void fillTxJsonParams(json& params, Tx tx);
    
    void watchTxStatus();

    const QMap<QString, WatchedTx> getWatchingTxns() { return watchingOps; }
    void addNewTxToWatch(const QString& newOpid, WatchedTx wtx); 

    const TxTableModel*               getTransactionsModel() { return transactionsTableModel; }
    YellowbackController*                getYellowback() { return yellowback; }
    FeatureGate*                      getFeatureGate() { return featureGate; }

    void shutdownZcashd();
    void noConnection();

    // The Shielded and Total rows of the Balance tab, from the last balance reply and the state of the Yugen upgrade
    void showShieldedBalance();
    struct ShieldedText {
        QString text, tip;
        QString totalNote;              // what the total does not say by itself
        bool    yugenLeftOut = false;   // the node's Yugen amount is not shown, and is not part of the total
    };
    // What the wallet held in Yugen when the node last reported it, with what was on its way
    struct HeldYugen { double amount; int height; };
    // A lower Yugen amount without a send that explains it is taken after this many blocks (updateHeldYugen)
    static constexpr int YUGEN_LOWER_BLOCKS = 100;
    struct YugenWallet {
        std::optional<bool> hasAddress;     // the node lists a Yugen address of this wallet; empty: not known
        bool restoring;                     // from its phrase
        bool locked;                        // the node answers with the account as it was at the last unlock
    };
    // The Balance tab's post-quantum line: transparent_pq of z_gettotalbalance 0 (own coins) plus `shared`, the
    // coins of this wallet's shared addresses (pqmultisig_list, in zatoshi). Empty when the node reports no split.
    static QString pqBalanceText(const json& own, qint64 shared);
    // The coins of the shared addresses the shared-address tab lists (balance and unconfirmed), in zatoshi
    static qint64 sharedBalance(const QList<Multisig::Account>& accounts);
    static ShieldedText shieldedText(const json& reply, const FeatureGate& gate, bool showUpcoming,
                                     const std::optional<HeldYugen>& held, const YugenWallet& wallet);
    bool isEmbedded() { return ezcashd != nullptr; }

    void createNewZaddr(bool sapling, const std::function<void(json)>& cb) { zrpc->createNewZaddr(sapling, cb); }
    void createNewTaddr(const std::function<void(json)>& cb, const char* type = nullptr) { zrpc->createNewTaddr(cb, type); }
    void createNewBonsaiAddr(const std::function<void(json)>& cb) { zrpc->createNewBonsaiAddr(cb); }

    void validateAddress(QString address, const std::function<void(json)>& cb) { zrpc->validateAddress(address, cb); }

    void fetchZPrivKey(QString addr, const std::function<void(json)>& cb) { zrpc->fetchZPrivKey(addr, cb); }
    void fetchTPrivKey(QString addr, const std::function<void(json)>& cb) { zrpc->fetchTPrivKey(addr, cb); }
    void fetchAllPrivKeys(const std::function<void(QList<QPair<QString, QString>>)> cb) { zrpc->fetchAllPrivKeys(cb); }

    void fetchZViewingKey(QString addr, const std::function<void(json)>& cb) { zrpc->fetchZViewingKey(addr, cb); }
    void fetchZIVK(QString addr, const std::function<void(json)>& cb) { zrpc->fetchZIVK(addr, cb); }
    void fetchAllViewingKeys(const std::function<void(QList<QPair<QString, QString>>)> cb) { zrpc->fetchAllViewingKeys(cb); }
    void fetchAllIVK(const std::function<void(QList<QPair<QString, QString>>)> cb) { zrpc->fetchAllIVK(cb); }

    void importZPrivKey(QString addr, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                        const std::function<void(QString)>& err = nullptr) { zrpc->importZPrivKey(addr, rescan, rescanHeight, cb, err); }
    void importTPrivKey(QString addr, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                        const std::function<void(QString)>& err = nullptr) { zrpc->importTPrivKey(addr, rescan, rescanHeight, cb, err); }
    void importZViewingKey(QString key, bool rescan, int rescanHeight, QString addr, const std::function<void(json)>& cb,
                           const std::function<void(QString)>& err = nullptr) { zrpc->importZViewingKey(key, rescan, rescanHeight, addr, cb, err); }
    void importZFVK(QString key, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                    const std::function<void(QString)>& err = nullptr) { zrpc->importZFVK(key, rescan, rescanHeight, cb, err); }

    void refreshRescanStatus();
    void closeRefreshStatusIfAlive();

    // Ycash 6.20.0: an import RPC with rescan is running (synchronously, inside the node).
    // begin pauses the wallet's calls and shows a busy dialog; end resumes and refreshes.
    void beginSyncRescan(const QString& what);
    void endSyncRescan();
    void rescanBlockchain(int startHeight, const std::function<void(json)>& cb) { zrpc->rescanBlockchain(startHeight, cb); }

    QString getDefaultSaplingAddress();
    QString getDefaultTAddress();   
    
    const MigrationStatus*      getMigrationStatus() { return &migrationStatus; }
    void  setMigrationStatus(bool status) { zrpc->setMigrationStatus(status); }
    
private:
    void refreshBalances(int height);
    void updateHeldYugen();
    bool yugenSendsExplain(double lower) const;
    json balanceReply = nullptr;        // the last z_gettotalbalance; null when not connected
    int  balanceRound = 0;              // counts refreshBalances: a reply of an earlier round is dropped
    int  balanceAsked = -1;             // the node's height when this round began
    int  balanceHeight = -1;            // the node's height when that reply was asked for; -1: it is of an earlier round
    std::optional<bool> yugenAddress;   // see YugenWallet::hasAddress; read just before that reply
    bool wasRestoring = false;
    bool wasLocked = false;
    QString balanceWallet;              // whose balance it is; empty until the node has named the wallet
    std::optional<HeldYugen> heldYugen;
    struct YugenSend { double amount; int height; };    // with its fee
    QList<YugenSend> yugenSends;        // in the last listtransactions
    int  yugenSendsRound = -1;          // the balanceRound it was asked for in
    QList<QString>                pqAddresses;
    QMap<QString, PqSpend::Coins> pqCoins;
    std::optional<int>            coinbaseStep;
    void forgetPostQuantum();
    void refreshCoinbaseStep();
    bool refreshAll = false;            // the connection was lost: the next refresh is a full one

    void refreshTransactions();    
    void refreshMigration();
    void refreshSentZTrans();
    void refreshReceivedZTrans(QList<QString> zaddresses);

    bool processUnspent     (const json& reply, QMap<QString, double>* newBalances, QList<UnspentOutput>* newUtxos);
    void updateUI           (bool anyUnconfirmed);

    void getInfoThenRefresh(bool force);
    
    QProcess*                   ezcashd                     = nullptr;

    QMap<QString, WatchedTx>    watchingOps;

    TxTableModel*               transactionsTableModel      = nullptr;
    BalancesTableModel*         balancesTableModel          = nullptr;

    DataModel*                  model;
    ZcashdRPC*                  zrpc;
    YellowbackController*          yellowback                     = nullptr;
    FeatureGate*                featureGate                 = nullptr;

    QTimer*                     timer;
    QTimer*                     txTimer;
    QTimer*                     priceTimer;

    Ui::MainWindow*             ui;
    MainWindow*                 main;

    // Sapling turnstile migration status (for the zcashd v2.0.5 tool)
    MigrationStatus             migrationStatus;

    RescanProgress*             rescanProgress              = nullptr;

    // Current balance in the UI. If this number updates, then refresh the UI
    QString                     currentBalance;
};

#endif // RPCCLIENT_H
