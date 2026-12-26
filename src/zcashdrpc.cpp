#include "zcashdrpc.h"
#include "settings.h"
#include "nodecompat.h"


ZcashdRPC::ZcashdRPC() {

}

ZcashdRPC::~ZcashdRPC() {
    delete conn;
}

void ZcashdRPC::setConnection(Connection* c) {
    if (conn) {
        delete conn;
    }
    
    conn = c;
}

void ZcashdRPC::doImportRPC(const json& payload, const std::function<void(json)>& cb,
                            const std::function<void(QString)>& err) {
    if (!err) {
        conn->doRPCWithDefaultErrorHandling(payload, cb);
        return;
    }
    conn->doRPCSafe(payload, cb, [=](QNetworkReply* reply, const json& parsed) {
        if (!parsed.is_discarded() && parsed.is_object() && parsed.find("error") != parsed.end() &&
                parsed["error"].is_object() && parsed["error"]["message"].is_string())
            err(QString::fromStdString(parsed["error"]["message"].get<std::string>()));
        else
            err(reply != nullptr ? reply->errorString() : QString("no reply from ycashd"));
    });
}

bool ZcashdRPC::haveConnection() {
    return conn != nullptr;
}

void ZcashdRPC::fetchTAddresses(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "getaddressesbyaccount"},
        {"params", {""}}
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

qint64 ZcashdRPC::timeOf(const json& tx) {
    for (const char* key : { "time", "blocktime" }) {
        auto it = tx.find(key);
        if (it != tx.end() && it->is_number_integer()) return it->get<qint64>();
    }
    return 0;
}

QString ZcashdRPC::textOf(const json& o, const char* key) {
    auto it = o.find(key);
    return it != o.end() && it->is_string() ? QString::fromStdString(it->get<std::string>()) : QString();
}

std::optional<double> ZcashdRPC::numberOf(const json& o, const char* key) {
    auto it = o.find(key);
    if (it == o.end() || !it->is_number()) return std::nullopt;
    return it->get<double>();
}

// A row that does not say is not left out
static bool isChange(const json& row) {
    auto it = row.find("change");
    return it != row.end() && it->is_boolean() && it->get<bool>();
}

void ZcashdRPC::fetchZAddresses(const std::function<void(json)>& cb, const std::function<void()>& failed) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_listaddresses"},
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb, failed);
}

// The node's own words, or the network's when it gave none
QString ZcashdRPC::errorText(QNetworkReply* reply, const json& parsed) {
    if (parsed.is_object() && parsed.count("error") && parsed["error"].is_object()) {
        const QString text = textOf(parsed["error"], "message");
        if (!text.isEmpty()) return text;
    }
    return reply->errorString();
}

static QString rescanning() {
    return QObject::tr("The wallet is rescanning. Try again when the rescan is done.");
}

void ZcashdRPC::fetchTransparentUnspent(const std::function<void(json, QSet<QString>)>& cb, const std::function<void(QString)>& err) {
    if (conn == nullptr) {
        if (err) err(QObject::tr("No Connection"));
        return;
    }

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "listunspent"},
        {"params", {0}}             // Get UTXOs with 0 confirmations as well.
    };

    auto answered = [=, this](const json& reply) {
        fetchOwnUnconfirmed(reply, [=](const QSet<QString>& own) { cb(reply, own); });
    };
    if (!err) return conn->doRPCWithDefaultErrorHandling(payload, answered);
    conn->doRPCSafe(payload, answered, [=](auto reply, auto parsed) { err(errorText(reply, parsed)); }, [=]() { err(rescanning()); });
}

void ZcashdRPC::fetchOwnUnconfirmed(const json& listunspent, const std::function<void(QSet<QString>)>& cb) {
    QSet<QString> txids;
    if (listunspent.is_array())
        for (const json& it : listunspent)
            if (it.is_object() && numberOf(it, "confirmations").value_or(1) < 1 && Settings::isPQTAddress(textOf(it, "address")))
                txids.insert(textOf(it, "txid"));
    if (txids.isEmpty()) return cb({});

    auto own  = std::make_shared<QSet<QString>>();
    auto left = std::make_shared<int>(txids.size());
    for (const QString& txid : txids)
        fetchTransaction(txid, [=](const json& tx) {
            // The node gives a fee for the wallet's own only. Without an answer it may be one: the amount is never too low
            if (!tx.is_object() || numberOf(tx, "fee")) own->insert(txid);
            if (--*left == 0) cb(*own);
        });
}

void ZcashdRPC::fetchZUnspent(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_listunspent"},
        {"params", {0}}             // Get UTXOs with 0 confirmations as well.
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::fetchZViewingKey(QString addr, const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_exportviewingkey"},
        {"params", { addr.toStdString() }},
    };
    
    conn->doRPCWithDefaultErrorHandling(payload, cb);
}


void ZcashdRPC::importZViewingKey(QString key, bool rescan, int rescanHeight, QString addr, const std::function<void(json)>& cb,
                          const std::function<void(QString)>& err) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_importivk"},
        {"params", NodeCompat::importIvkParams(conn->nodeVersion, key, rescan, rescanHeight, addr)},
    };
    
    doImportRPC(payload, cb, err);
}

void ZcashdRPC::importZFVK(QString key, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                          const std::function<void(QString)>& err) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_importviewingkey"},
        {"params", { key.toStdString(), (rescan? "yes" : "no"), rescanHeight }},
    };

    doImportRPC(payload, cb, err);
}

void ZcashdRPC::fetchZIVK(QString addr, const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_exportivk"},
        {"params", { addr.toStdString() }},
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}


void ZcashdRPC::importZIVK(QString key, bool rescan, int rescanHeight, QString addr, const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_importivk"},
        {"params", NodeCompat::importIvkParams(conn->nodeVersion, key, rescan, rescanHeight, addr)},
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::refreshRescanStatus(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    // Ycash 6.20.0 has no getrescaninfo, and no background rescan to report
    if (!NodeCompat::hasRescanRpcs(conn->nodeVersion))
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "getrescaninfo"}
    };

    // We'll call with ignore error, because if the ycashd is old, it might not support the
    // rescan status
    conn->doRPCIgnoreError(payload,cb);
}


void ZcashdRPC::rescanBlockchain(int startHeight, const std::function<void(json)>& cb) {
    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "rescanblockchain"},
        {"params", {startHeight}}
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::createNewZaddr(bool sapling, const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_getnewaddress"},
        {"params", { sapling ? "sapling" : "sprout" }},
    };
    
    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::createNewTaddr(const std::function<void(json)>& cb, const char* type) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "getnewaddress"},
    };
    if (type != nullptr) payload["params"] = json::array({ "", type });

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::fetchZPrivKey(QString addr, const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_exportkey"},
        {"params", { addr.toStdString() }},
    };
    
    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::fetchTPrivKey(QString addr, const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "dumpprivkey"},
        {"params", { addr.toStdString() }},
    };
    
    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::importZPrivKey(QString key, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                          const std::function<void(QString)>& err) {
    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_importkey"},
        {"params", { key.toStdString(), (rescan? "yes" : "no"), rescanHeight }},
    };
    
    doImportRPC(payload, cb, err);
}



void ZcashdRPC::importTPrivKey(QString key, bool rescan, int rescanHeight, const std::function<void(json)>& cb,
                          const std::function<void(QString)>& err) {
    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "importprivkey"},
        {"params", NodeCompat::importPrivKeyParams(conn->nodeVersion, key, rescan, rescanHeight)},
    };
    
    doImportRPC(payload, cb, err);
}

void ZcashdRPC::validateAddress(QString address, const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    QString method = Settings::isZAddress(address) ? "z_validateaddress" : "validateaddress";

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", method.toStdString() },
        {"params", { address.toStdString() } },
    };
    
    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::fetchBalance(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_gettotalbalance"},
        {"params", {0}}             // Get Unconfirmed balance as well.
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::fetchBalanceWithWatchOnly(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_gettotalbalance"},
        {"params", {0, true}}       // watch-only included: the node counts Falcon multisig coins as post-quantum (FN-DSA-512)
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::fetchTransactions(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "listtransactions"}
    };

    conn->doRPCWithDefaultErrorHandling(payload, cb);
}

void ZcashdRPC::sendZTransaction(json params, const std::function<void(json)>& cb, 
    const std::function<void(QString)>& err, const char* method) {
    if (conn == nullptr)
        return err(QObject::tr("No Connection"));

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", method},
        {"params", params}
    };

    conn->doRPCSafe(payload, cb, [=](auto reply, auto parsed) { err(errorText(reply, parsed)); }, [=]() { err(rescanning()); });
}

void ZcashdRPC::fetchTransaction(const QString& txid, const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "gettransaction"},
        {"params", { txid.toStdString() }}
    };

    conn->doRPCSafe(payload, cb, [=](auto, auto) { cb(nullptr); }, [=]() { cb(nullptr); });
}

void ZcashdRPC::fetchCoinbaseStep(const std::function<void(std::optional<int>)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "getblocktemplate"}
    };

    conn->doRPCSafe(payload, [=](const json& reply) {
        auto it = reply.find("pqcoinbase");
        const auto step = it != reply.end() && it->is_object() ? numberOf(*it, "step") : std::nullopt;
        cb(step && *step >= 0 && *step <= 2 ? std::optional<int>((int)*step) : std::nullopt);
    }, [=](auto, auto) { cb(std::nullopt); });
}

void ZcashdRPC::fetchInfo(const std::function<void(json)>& cb, 
    const std::function<void(QNetworkReply*, const json&)>&  err) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "getinfo"}
    };

    conn->doRPCSafe(payload, cb, err); 
}

void ZcashdRPC::fetchBlockchainInfo(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "getblockchaininfo"}
    };

    conn->doRPCIgnoreError(payload, cb);
}

void ZcashdRPC::fetchNetSolOps(const std::function<void(qint64)> cb) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "getnetworksolps"}
    };

    conn->doRPCIgnoreError(payload, [=, this](const json& reply) {
        qint64 solrate = reply.get<json::number_unsigned_t>();
        cb(solrate);
    });
}

void ZcashdRPC::fetchMigrationStatus(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    if (!Settings::getInstance()->isSaplingActive()) {
        return;
    }

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_getmigrationstatus"},
    };
    
    conn->doRPCWithDefaultErrorHandling(payload, cb);
}


void ZcashdRPC::setMigrationStatus(bool enabled) {
    if (conn == nullptr)
        return;

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_setmigration"},
        {"params", {enabled}}  
    };

    conn->doRPCWithDefaultErrorHandling(payload, [=, this](json) {
        // Ignore return value.
    });
}


/**
 * Method to export all full viewing keys at once
 */ 
void ZcashdRPC::fetchAllViewingKeys(const std::function<void(QList<QPair<QString, QString>>)> cb) {
    if (conn == nullptr) {
        // No connection, just return
        return;
    }

    json getAddressPayload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_listaddresses"},
        {"params", {false}}
    };

    conn->doRPCWithDefaultErrorHandling(getAddressPayload, [=, this](json resp) {
        QList<QString> addrs;
        for (auto addr : resp.get<json::array_t>()) {
            addrs.push_back(QString::fromStdString(addr.get<json::string_t>()));
        }

        // Then, do a batch request to get all the extended FVKs
        conn->doBatchRPC<QString>(
            addrs, 
            [=, this](auto addr) {
                json payload = {
                    {"jsonrpc", "1.0"},
                    {"id", "someid"},
                    {"method", "z_exportviewingkey"},
                    {"params", { addr.toStdString() }},
                };
                return payload;
            },
            [=, this](QMap<QString, json>* privkeys) {
                QList<QPair<QString, QString>> allKeys;
                for (QString addr: privkeys->keys()) {
                    allKeys.push_back(
                        QPair<QString, QString>(
                            addr, 
                            QString::fromStdString(privkeys->value(addr).get<json::string_t>())));
                }

                cb(allKeys);
                delete privkeys;
            }
        );
    });
}

/**
 * Method to export all full viewing keys at once
 */
void ZcashdRPC::fetchAllIVK(const std::function<void(QList<QPair<QString, QString>>)> cb) {
    if (conn == nullptr) {
        // No connection, just return
        return;
    }

    json getAddressPayload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_listaddresses"},
        {"params", {true}}
    };

    conn->doRPCWithDefaultErrorHandling(getAddressPayload, [=, this](json resp) {
        QList<QString> addrs;
        for (auto addr : resp.get<json::array_t>()) {
            addrs.push_back(QString::fromStdString(addr.get<json::string_t>()));
        }

        // Then, do a batch request to get all the IVKs
        conn->doBatchRPC<QString>(
            addrs,
            [=, this](auto addr) {
                json payload = {
                    {"jsonrpc", "1.0"},
                    {"id", "someid"},
                    {"method", "z_exportivk"},
                    {"params", { addr.toStdString() }},
                };
                return payload;
            },
            [=, this](QMap<QString, json>* privkeys) {
                QList<QPair<QString, QString>> allKeys;
                for (QString addr: privkeys->keys()) {
                    allKeys.push_back(
                        QPair<QString, QString>(
                            addr,
                            QString::fromStdString(privkeys->value(addr).get<json::string_t>())));
                }

                cb(allKeys);
                delete privkeys;
            }
        );
    });
}


/**
 * Method to get all the private keys for both z and t addresses. It will make 2 batch calls,
 * combine the result, and call the callback with a single list containing both the s-addr and y-addr
 * private keys
 */ 
void ZcashdRPC::fetchAllPrivKeys(const std::function<void(QList<QPair<QString, QString>>)> cb) {
    if (conn == nullptr) {
        // No connection, just return
        return;
    }

    // A special function that will call the callback when two lists have been added
    auto holder = new QPair<int, QList<QPair<QString, QString>>>();
    holder->first = 0;  // This is the number of times the callback has been called, initialized to 0
    auto fnCombineTwoLists = [=, this](QList<QPair<QString, QString>> list) {
        // Increment the callback counter
        holder->first++;    

        // Add all
        std::copy(list.begin(), list.end(), std::back_inserter(holder->second));
        
        // And if the caller has been called twice, do the parent callback with the 
        // collected list
        if (holder->first == 2) {
            // Sort so z addresses are on top
            std::sort(holder->second.begin(), holder->second.end(), 
                        [=, this](auto a, auto b) { return a.first > b.first; });

            cb(holder->second);
            delete holder;
        }            
    };

    // A utility fn to do the batch calling
    auto fnDoBatchGetPrivKeys = [=, this](json getAddressPayload, std::string privKeyDumpMethodName) {
        conn->doRPCWithDefaultErrorHandling(getAddressPayload, [=, this](json resp) {
            QList<QString> addrs;
            for (auto addr : resp.get<json::array_t>()) {   
                addrs.push_back(QString::fromStdString(addr.get<json::string_t>()));
            }
            // The node exports no key of a post-quantum address
            addrs.removeIf([](const QString& a) { return Settings::isPQTAddress(a); });
            if (addrs.isEmpty()) return fnCombineTwoLists({});

            // Then, do a batch request to get all the private keys
            conn->doBatchRPC<QString>(
                addrs, 
                [=, this](auto addr) {
                    json payload = {
                        {"jsonrpc", "1.0"},
                        {"id", "someid"},
                        {"method", privKeyDumpMethodName},
                        {"params", { addr.toStdString() }},
                    };
                    return payload;
                },
                [=, this](QMap<QString, json>* privkeys) {
                    QList<QPair<QString, QString>> allTKeys;
                    for (QString addr: privkeys->keys()) {
                        allTKeys.push_back(
                            QPair<QString, QString>(
                                addr, 
                                QString::fromStdString(privkeys->value(addr).get<json::string_t>())));
                    }

                    fnCombineTwoLists(allTKeys);
                    delete privkeys;
                }
            );
        });
    };

    // First get all the t and z addresses.
    json payloadT = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "getaddressesbyaccount"},
        {"params", {""} }
    };

    json payloadZ = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_listaddresses"}
    };

    fnDoBatchGetPrivKeys(payloadT, "dumpprivkey");
    fnDoBatchGetPrivKeys(payloadZ, "z_exportkey");
}

void ZcashdRPC::fetchOpStatus(const std::function<void(json)>& cb) {
    if (conn == nullptr)
        return;

    // Make an RPC to load pending operation statues
    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "z_getoperationstatus"},
    };

    conn->doRPCIgnoreError(payload, cb);
}

void ZcashdRPC::fetchReceivedTTrans(QList<QString> txids, QList<TransactionItem> sentZTxs,
                const std::function<void(QList<TransactionItem>)> txdataFn) {
    if (conn == nullptr)
        return;

    // Look up all the txids to get the confirmation count for them.
    conn->doBatchRPC<QString>(txids,
        [=, this](QString txid) {
            json payload = {
                {"jsonrpc", "1.0"},
                {"id", "senttxid"},
                {"method", "gettransaction"},
                {"params", {txid.toStdString()}} 
            };

            return payload;
        },          
        [=, this](QMap<QString, json>* txidList) {
            auto newSentZTxs = sentZTxs;
            // Update the original sent list with the confirmation count
            // TODO: This whole thing is kinda inefficient. We should probably just update the file
            // with the confirmed block number, so we don't have to keep calling gettransaction for the
            // sent items.
            for (TransactionItem& sentTx: newSentZTxs) {
                auto j = txidList->value(sentTx.txid);
                if (j.is_null())
                    continue;
                auto error = j["confirmations"].is_null();
                if (!error)
                    sentTx.confirmations = j["confirmations"].get<json::number_integer_t>();
            }
            
            txdataFn(newSentZTxs);
            delete txidList;
        }
     );
}


// ycashd and yewd list all the notes of the Yugen account for each Yugen address asked, with the account's
// first address in every row. A row stays with the address it names. One that names an address that was not
// asked for or gave no answer, or that names none, is kept too, once.
static void eachYugenReceiptOnce(QMap<QString, json>& replies) {
    QSet<QString> answered, seen;
    for (auto it = replies.begin(); it != replies.end(); it++) {
        if (it.value().is_array()) answered.insert(it.key());
        else it.value() = json::array();        // refused: the Yugen account cannot answer now
    }
    for (auto it = replies.begin(); it != replies.end(); it++) {
        if (!Settings::isYugenAddress(it.key())) continue;
        json kept = json::array();
        for (const json& row : it.value()) {
            const QString owner = ZcashdRPC::textOf(row, "address");
            if (owner != it.key()) {
                if (answered.contains(owner)) continue;
                const auto out = ZcashdRPC::numberOf(row, "outindex");
                const QString id = ZcashdRPC::textOf(row, "txid") + "/" + QString::number(out.value_or(-1), 'f', 0);
                if (out && seen.contains(id)) continue;
                seen.insert(id);
            }
            kept.push_back(row);
        }
        it.value() = kept;
    }
}

// Refresh received z txs by calling z_listreceivedbyaddress/gettransaction
void ZcashdRPC::fetchReceivedZTrans(QList<QString> zaddrs, const std::function<void(QString)> usedAddrFn,
        const std::function<void(QList<TransactionItem>)> txdataFn) {
    if (conn == nullptr)
        return;


    // This method is complicated because z_listreceivedbyaddress only returns the txid, and 
    // we have to make a follow up call to gettransaction to get details of that transaction. 
    // Additionally, it has to be done in batches, because there are multiple y-Addresses, 
    // and each y-Addr can have multiple received txs. 

    // 1. For each y-Addr, get list of received txs    
    conn->doBatchRPC<QString>(zaddrs,
        [=, this](QString zaddr) {
            json payload = {
                {"jsonrpc", "1.0"},
                {"id", "z_lrba"},
                {"method", "z_listreceivedbyaddress"},
                {"params", {zaddr.toStdString(), 0}}      // Accept 0 conf as well.
            };

            return payload;
        },          
        [=, this](QMap<QString, json>* zaddrTxids) {
            // Process all txids, removing duplicates. This can happen if the same address
            // appears multiple times in a single tx's outputs.
            QSet<QString> txids;
            QMap<QString, QString> memos;
            // Before that: which Yugen address was paid is not in the rows, so none is called unused
            for (auto it = zaddrTxids->constBegin(); it != zaddrTxids->constEnd(); it++)
                if (it.value().is_array() && !it.value().empty()) usedAddrFn(it.key());
            eachYugenReceiptOnce(*zaddrTxids);
            for (auto it = zaddrTxids->constBegin(); it != zaddrTxids->constEnd(); it++) {
                auto zaddr = it.key();
                for (auto& i : it.value().get<json::array_t>()) {   
                    // Filter out change txs
                    auto txid = textOf(i, "txid");
                    if (!isChange(i) && !txid.isEmpty()) {
                        txids.insert(txid);    

                        // Check for Memos
                        QString memoBytes = textOf(i, "memo");
                        if (!memoBytes.startsWith("f600") && memoBytes != "f6")  {     // f6: a Yugen note without a memo
                            QString memo(QByteArray::fromHex(memoBytes.toUtf8()));
                            if (!memo.trimmed().isEmpty())
                                memos[zaddr + txid] = memo;
                        }
                    }
                }                        
            }

            // 2. For all txids, go and get the details of that txid.
            conn->doBatchRPC<QString>(QList<QString>(txids.begin(), txids.end()),
                [=, this](QString txid) {
                    json payload = {
                        {"jsonrpc", "1.0"},
                        {"id",  "gettx"},
                        {"method", "gettransaction"},
                        {"params", {txid.toStdString()}}
                    };

                    return payload;
                },
                [=, this](QMap<QString, json>* txidDetails) {
                    QList<TransactionItem> txdata;

                    // Combine them both together. For every zAddr's txid, get the amount, fee, confirmations and time
                    for (auto it = zaddrTxids->constBegin(); it != zaddrTxids->constEnd(); it++) {                        
                        for (auto& i : it.value().get<json::array_t>()) {   
                            // Filter out change txs
                            if (isChange(i))
                                continue;
                            
                            auto zaddr = it.key();
                            auto txid  = textOf(i, "txid");

                            // Lookup txid in the map
                            auto txidInfo = txidDetails->value(txid);

                            if (txidInfo.find("confirmations") == txidInfo.end()) continue;    // the node gave no answer
                            qint64 timestamp = timeOf(txidInfo);
                            
                            auto amount        = numberOf(i, "amount");
                            auto confirmations = static_cast<long>(numberOf(txidInfo, "confirmations").value_or(0));
                            if (txid.isEmpty() || !amount) continue;

                            TransactionItem tx{ QString("receive"), timestamp, zaddr, txid, *amount, 
                                                confirmations, "", memos.value(zaddr + txid, "") };
                            txdata.push_front(tx);
                        }
                    }

                    txdataFn(txdata);

                    // Cleanup both responses;
                    delete zaddrTxids;
                    delete txidDetails;
                }
            );
        }
    );
} 
