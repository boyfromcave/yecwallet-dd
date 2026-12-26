#ifndef ZCASHDRPC_H
#define ZCASHDRPC_H

#include "precompiled.h"

#include "connection.h"

using json = nlohmann::json;

struct TransactionItem {
    QString         type;
    qint64          datetime;
    QString         address;
    QString         txid;
    double          amount;
    long            confirmations;
    QString         fromAddr;
    QString         memo;
};


class ZcashdRPC {
public:
    ZcashdRPC();
    ~ZcashdRPC();

    bool haveConnection();
    void setConnection(Connection* c);
    Connection* getConnection() { return conn; }

    // `own`: of its unconfirmed post-quantum coins, the transactions that this wallet made. The node spends such
    // coins at once, and those from others only when confirmed. With no err the standard dialog shows the error.
    void fetchTransparentUnspent  (const std::function<void(json, QSet<QString> own)>& cb, const std::function<void(QString)>& err = nullptr);
    void fetchZUnspent            (const std::function<void(json)>& cb);
    void fetchTransactions        (const std::function<void(json)>& cb);
    // Of a gettransaction reply or a listtransactions row, in seconds; 0: not given. The node gives none for a
    // transaction that only its Yugen account knows.
    static qint64 timeOf(const json& tx);
    // A field of another type counts as absent
    static QString               textOf(const json& o, const char* key);
    static std::optional<double> numberOf(const json& o, const char* key);

    void fetchZAddresses          (const std::function<void(json)>& cb, const std::function<void()>& failed = nullptr);
    void fetchTAddresses          (const std::function<void(json)>& cb);

    void fetchReceivedZTrans(QList<QString> zaddrs, const std::function<void(QString)> usedAddrFn,
        const std::function<void(QList<TransactionItem>)> txdataFn);
    void fetchReceivedTTrans(QList<QString> txids, QList<TransactionItem> sentZtxs,
    const std::function<void(QList<TransactionItem>)> txdataFn);

    void fetchInfo(const std::function<void(json)>& cb, 
                    const std::function<void(QNetworkReply*, const json&)>& err);
    void fetchBlockchainInfo(const std::function<void(json)>& cb);
    void fetchNetSolOps(const std::function<void(qint64)> cb);
    void fetchOpStatus(const std::function<void(json)>& cb);

    void fetchMigrationStatus(const std::function<void(json)>& cb);
    void setMigrationStatus(bool enabled);

    void fetchBalance(const std::function<void(json)>& cb);
    void fetchBalanceWithWatchOnly(const std::function<void(json)>& cb);   // z_gettotalbalance 0 true: shared addresses too

    void createNewZaddr(bool sapling, const std::function<void(json)>& cb);
    // `type`: "pq" or "pqslh" for a post-quantum address; null for an ordinary one
    void createNewTaddr(const std::function<void(json)>& cb, const char* type = nullptr);
    
    void refreshRescanStatus(const std::function<void(json)>& cb);
    void rescanBlockchain(int startHeight, const std::function<void(json)>& cb);
    void importZViewingKey(QString key, bool rescan, int rescanHeight, QString addr, const std::function<void(json)>& cb,
                        const std::function<void(QString)>& err = nullptr);
    void importZFVK(QString key, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                        const std::function<void(QString)>& err = nullptr);
    void importZIVK(QString key, bool rescan, int rescanHeight, QString addr, const std::function<void(json)>& cb);
    
    void fetchZPrivKey(QString addr, const std::function<void(json)>& cb);
    void fetchTPrivKey(QString addr, const std::function<void(json)>& cb);
    void fetchZViewingKey(QString addr, const std::function<void(json)>& cb);
    void fetchZIVK(QString addr, const std::function<void(json)>& cb);

    void importZPrivKey(QString addr, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                        const std::function<void(QString)>& err = nullptr);
    void importTPrivKey(QString addr, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                        const std::function<void(QString)>& err = nullptr);
    
    void validateAddress(QString address, const std::function<void(json)>& cb);

    void fetchAllPrivKeys(const std::function<void(QList<QPair<QString, QString>>)>);
    void fetchAllViewingKeys(const std::function<void(QList<QPair<QString, QString>>)> cb);
    void fetchAllIVK(const std::function<void(QList<QPair<QString, QString>>)> cb);
    
    void sendZTransaction(json params, const std::function<void(json)>& cb, const std::function<void(QString)>& err,
                          const char* method = "z_sendmany");
    // An error is not shown; the reply is then null
    void fetchTransaction(const QString& txid, const std::function<void(json)>& cb);
    // The step of the post-quantum coinbase rule at the next block; empty when the node does not say
    void fetchCoinbaseStep(const std::function<void(std::optional<int>)>& cb);

private:
    void fetchOwnUnconfirmed(const json& listunspent, const std::function<void(QSet<QString>)>& cb);
    static QString errorText(QNetworkReply* reply, const json& parsed);
    // An import: with no err the node's error is shown in the standard dialog, as always; with
    // err, the caller handles it (the Ycash 6.20.0 import-rescan, which must end its busy state).
    void doImportRPC(const json& payload, const std::function<void(json)>& cb,
                     const std::function<void(QString)>& err);

    Connection*  conn                        = nullptr;
};

#endif // ZCASHDRPC_H
