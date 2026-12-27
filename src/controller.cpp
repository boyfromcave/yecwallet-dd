#include "controller.h"
#include "multisigtab.h"

#include "addressbook.h"
#include "featuregate.h"
#include "settings.h"
#include "senttxstore.h"
#include "turnstile.h"
#include "version.h"
#include "rescanprogress.h"
#include "nodecompat.h"
#include "yellowbackcontroller.h"

using json = nlohmann::json;

Controller::Controller(MainWindow* main) {
    auto cl = new ConnectionLoader(main, this);

    // Execute the load connection async, so we can set up the rest of RPC properly. 
    QTimer::singleShot(1, [=, this]() { cl->loadConnection(); });

    this->main = main;
    this->ui = main->ui;

    // Setup balances table model
    balancesTableModel = new BalancesTableModel(main->ui->balancesTable);
    main->ui->balancesTable->setModel(balancesTableModel);

    // Setup transactions table model
    transactionsTableModel = new TxTableModel(ui->transactionsTable);
    main->ui->transactionsTable->setModel(transactionsTableModel);
    
    // Set up timer to refresh Price
    priceTimer = new QTimer(main);
    QObject::connect(priceTimer, &QTimer::timeout, [=, this]() {
        if (Settings::getInstance()->getAllowFetchPrices())
            refreshZECPrice();
    });
    priceTimer->start(Settings::priceRefreshSpeed);  // Every hour

    // Set up a timer to refresh the UI every few seconds
    timer = new QTimer(main);
    QObject::connect(timer, &QTimer::timeout, [=, this]() {
        refresh();
    });
    timer->start(Settings::updateSpeed);    

    // Set up the timer to watch for tx status
    txTimer = new QTimer(main);
    QObject::connect(txTimer, &QTimer::timeout, [=, this]() {
        watchTxStatus();
    });
    // Start at every 10s. When an operation is pending, this will change to every second
    txTimer->start(Settings::updateSpeed);  

    // Create the data model
    model = new DataModel();

    // Crate the ZcashdRPC 
    zrpc = new ZcashdRPC();

    // Which upgrades the node's network has; fed by the getblockchaininfo of every refresh
    featureGate = new FeatureGate();
    QObject::connect(featureGate, &FeatureGate::featureStateChanged, featureGate, [=, this]() { showShieldedBalance(); main->updatePQAddrType(); });
    QObject::connect(featureGate, &FeatureGate::countdownChanged,    featureGate, [=, this]() { showShieldedBalance(); });

    // Yellowback: every yed_* call goes through this, on the same Connection
    yellowback = new YellowbackController(main, this);
    QObject::connect(yellowback, &YellowbackController::walletRead, yellowback, [=, this]() {
        if (yellowback->walletId().isEmpty()) heldYugen.reset();
        // Just restored or unlocked: the balance may have been read before that
        const bool again = (wasRestoring && !yellowback->isRestoring()) || (wasLocked && !yellowback->isLocked());
        wasRestoring = yellowback->isRestoring();
        wasLocked    = yellowback->isLocked();
        if (again && balanceAsked >= 0) refreshBalances(balanceAsked);
        updateHeldYugen();
        showShieldedBalance();
    });
    // The ordinary Transactions tab labels Yellowback transactions from the Yellowback ledger (DigiByte v9.26.7 wave 5)
    QObject::connect(yellowback, &YellowbackController::transactionsUpdated, yellowback, [=, this]() {
        transactionsTableModel->setYellowbackAnnotations(yellowback->stockAnnotations());
    });

    // Initialize the migration status to unavailable.
    this->migrationStatus.available = false;
}

Controller::~Controller() {
    delete timer;
    delete txTimer;

    delete transactionsTableModel;
    delete balancesTableModel;

    delete model;
    delete zrpc;
    delete yellowback;
    delete featureGate;
}

void Controller::setEZcashd(QProcess* p) {
    if (p == nullptr) {
        return;
    }

    ezcashd = p;
    
    if (ezcashd && ui->tabWidget->indexOf(main->zcashdtab) == -1) {   // Yellowback tab now sits at index 4
        ui->tabWidget->addTab(main->zcashdtab, "ycashd");
    }
}

// Called when a connection to zcashd is available. 
void Controller::setConnection(Connection* c) {
    if (c == nullptr) return;

    this->zrpc->setConnection(c);
    featureGate->reset();
    heldYugen.reset();
    forgetPostQuantum();

    ui->statusBar->showMessage("Ready!");

    // See if we need to remove the reindex/rescan flags from the zcash.conf file
    auto zcashConfLocation = Settings::getInstance()->getZcashdConfLocation();
    Settings::removeFromZcashConf(zcashConfLocation, "rescan");
    Settings::removeFromZcashConf(zcashConfLocation, "reindex");

    // If we're allowed to get the Zec Price, get the prices
    if (Settings::getInstance()->getAllowFetchPrices())
        refreshZECPrice();

    // If we're allowed to check for updates, check for a new release
    if (Settings::getInstance()->getCheckForUpdates())
        checkForUpdate();

    // Yellowback: version check and conf repair offer, then its own first refresh
    yellowback->onConnected();
    // Shared addresses: another node, perhaps another wallet (every reconnect)
    if (main->multisigTab != nullptr) main->multisigTab->onConnected();

    // Force update, because this might be coming from a settings update
    // where we need to immediately refresh
    refresh(true);
}


// Build the RPC JSON Parameters for this tx
void Controller::fillTxJsonParams(json& params, Tx tx) {   
    Q_ASSERT(params.is_array());
    // Get all the addresses and amounts
    json allRecepients = json::array();

    // For each addr/amt/memo, construct the JSON and also build the confirm dialog box    
    for (int i=0; i < tx.toAddrs.size(); i++) {
        auto toAddr = tx.toAddrs[i];

        // Construct the JSON params
        json rec = json::object();
        rec["address"]      = toAddr.addr.toStdString();
        // Force it through string for rounding. Without this, decimal points beyond 8 places
        // will appear, causing an "invalid amount" error
        rec["amount"]       = Settings::getDecimalString(toAddr.amount).toStdString(); //.toDouble(); 
        if (Settings::isZAddress(toAddr.addr) && !toAddr.encodedMemo.trimmed().isEmpty())
            rec["memo"]     = toAddr.encodedMemo.toStdString();

        allRecepients.push_back(rec);
    }

    // Add sender    
    params.push_back(tx.fromAddr.toStdString());
    params.push_back(allRecepients);

    // Add fees
    params.push_back(1); // minconf
    // A post-quantum input needs a larger fee than the wallet's fixed one;
    // a null fee lets the node compute it.
    if (Settings::isPQTAddress(tx.fromAddr))
        params.push_back(nullptr);
    else
        params.push_back(tx.fee);
}


void Controller::noConnection() {    
    QIcon i = QApplication::style()->standardIcon(QStyle::SP_MessageBoxCritical);
    main->statusIcon->setPixmap(i.pixmap(16, 16));
    main->statusIcon->setToolTip("");
    main->statusLabel->setText(QObject::tr("No Connection"));
    main->statusLabel->setToolTip("");
    main->ui->statusBar->showMessage(QObject::tr("No Connection"), 1000);

    // Clear balances table.
    QMap<QString, double> emptyBalances;
    QList<UnspentOutput>  emptyOutputs;
    balancesTableModel->setNewData(emptyBalances, emptyOutputs);

    // Clear Transactions table.
    QList<TransactionItem> emptyTxs;
    transactionsTableModel->addTData(emptyTxs);
    transactionsTableModel->addZRecvData(emptyTxs);
    transactionsTableModel->addZSentData(emptyTxs);

    // The node may come back with another network, another wallet or a chain that it builds again
    refreshAll = true;
    featureGate->reset();
    heldYugen.reset();
    forgetPostQuantum();

    // Clear balances
    balanceReply  = nullptr;
    balanceHeight = balanceAsked = -1;
    balanceRound++;
    main->setPqBalanceText(QString());
    ui->balSheilded->setText("");
    ui->balTransparent->setText("");
    ui->balTotal->setText("");
    ui->balTotalUsd->setText("");

    ui->balSheilded->setToolTip("");
    ui->balTransparent->setToolTip("");
    ui->balTotal->setToolTip("");
    ui->balTotalUsd->setToolTip("");

    // Clear send tab from address
    ui->inputsCombo->clear();
}

// Refresh received z txs by calling z_listreceivedbyaddress/gettransaction
void Controller::refreshReceivedZTrans(QList<QString> zaddrs) {
    if (!zrpc->haveConnection()) 
        return noConnection();

    // We'll only refresh the received Z txs if settings allows us.
    if (!Settings::getInstance()->getSaveZtxs()) {
        QList<TransactionItem> emptylist;
        transactionsTableModel->addZRecvData(emptylist);
        return;
    }
        
    zrpc->fetchReceivedZTrans(zaddrs, 
    [=, this](QString addr) {
        model->markAddressUsed(addr);
    },
    [=, this](QList<TransactionItem> txdata) {
        transactionsTableModel->addZRecvData(txdata);
    }
    );
} 

void Controller::refreshRescanStatus() {
    zrpc->refreshRescanStatus([=, this](const json& reply) {
        // Anything but "rescanning": true is no rescan
        if (reply.is_object() && reply.value("rescanning", json()).is_boolean() && reply["rescanning"].get<bool>()) {
            // It is rescanning. If there is not dialog, open one.
            if (!rescanProgress) {
                rescanProgress = new RescanProgress(main);
            }

            // If it is rescanning, show the progress and skip the data update
            const json progress = reply.value("rescanprogress", json());
            double value = progress.is_number() ? progress.get<double>() : 0.0;
            rescanProgress->updateProgress((int) value);
        } else {
            this->closeRefreshStatusIfAlive();
        }
    });
}

void Controller::closeRefreshStatusIfAlive() {
    // For some bizare reason, this function is re-entering on MacOS. That is, while
    // "delete rescanProgress" is executing, this function gets called again, on the same
    // thread. So use a mutex to prevent double deletes
    static QMutex progressDeleteLock;

    if (progressDeleteLock.tryLock()) {
        if (rescanProgress) {
            rescanProgress->closeProgress();
            delete rescanProgress;
            rescanProgress = nullptr;        

            // Update the status bar
            ui->statusBar->showMessage(QObject::tr("Rescan finished"));
        }

        progressDeleteLock.unlock();
    }
    
}

void Controller::beginSyncRescan(const QString& what) {
    auto conn = getConnection();
    if (conn == nullptr)
        return;
    conn->syncRescanInFlight = true;
    if (!rescanProgress) {
        rescanProgress = new RescanProgress(main);
        rescanProgress->setBusy(what);
    }
    ui->statusBar->showMessage(QObject::tr("Importing and rescanning. Please wait..."));
}

void Controller::endSyncRescan() {
    auto conn = getConnection();
    if (conn != nullptr)
        conn->syncRescanInFlight = false;
    closeRefreshStatusIfAlive();
    refresh(true);
}

/// This will refresh all the balance data from zcashd
void Controller::refresh(bool force) {
    if (!zrpc->haveConnection()) 
        return noConnection();

    getInfoThenRefresh(force);
}


void Controller::getInfoThenRefresh(bool force) {
    if (!zrpc->haveConnection()) 
        return noConnection();

    static bool prevCallSucceeded = false;

    zrpc->fetchInfo([=, this](const json& reply) {   
        prevCallSucceeded = true;
        // Testnet?
        if (!reply["testnet"].is_null()) {
            Settings::getInstance()->setTestnet(reply["testnet"].get<json::boolean_t>());
        };

        // Connected, so display checkmark.
        QIcon i(":/icons/res/connected.gif");
        main->statusIcon->setPixmap(i.pixmap(16, 16));

        static int    lastBlock = 0;
        int curBlock  = reply["blocks"].get<json::number_integer_t>();
        int version = reply["version"].get<json::number_integer_t>();
        Settings::getInstance()->setZcashdVersion(version);

        if ( force || refreshAll || (curBlock != lastBlock) ) {
            // Something changed, so refresh everything.
            lastBlock = curBlock;
            refreshAll = false;

            refreshBalances(curBlock);  // This calls refreshTransactions() and refreshAddresses(), and that refreshZSentTransactions() and refreshReceivedZTrans()
            refreshMigration();     // Sapling turnstile migration status.
            yellowback->refresh(force); // Yellowback index, balance, positions, transactions
        }

        int connections = reply["connections"].get<json::number_integer_t>();
        Settings::getInstance()->setPeers(connections);

        if (connections == 0) {
            // If there are no peers connected, then the internet is probably off or something else is wrong. 
            QIcon i = QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning);
            main->statusIcon->setPixmap(i.pixmap(16, 16));
        }

        // Get network sol/s
        if (ezcashd) {
            zrpc->fetchNetSolOps([=, this](qint64 solrate) {
                ui->numconnections->setText(QString::number(connections));
                ui->solrate->setText(QString::number(solrate) % " Sol/s");
            });
        } 

        // Call to see if the blockchain is syncing, and which upgrades the network has.
        featureGate->poll(getConnection(), Settings::getInstance()->isTestnet(), curBlock, [=, this]() {
            const double progress        = featureGate->progress();
            const bool   isSyncing       = featureGate->isSyncing();
            const int    blockNumber     = featureGate->tipHeight();
            const int    estimatedheight = featureGate->estimatedHeight();

            // Whether the balances of this refresh may be recorded is known only now
            yellowback->chainRead();
            updateHeldYugen();
            showShieldedBalance();
            if (main->multisigTab != nullptr) { main->multisigTab->refresh(); main->updateMultisigShown(); }
            main->updatePqFeaturesShown();

            Settings::getInstance()->setSyncing(isSyncing);
            Settings::getInstance()->setBlockNumber(blockNumber);

            // Update zcashd tab if it exists
            if (ezcashd) {
                if (isSyncing) {
                    QString txt = QString::number(blockNumber);
                    if (estimatedheight > 0) {
                        txt = txt % " / ~" % QString::number(estimatedheight);
                    }
                    txt = txt %  " ( " % QString::number(progress * 100, 'f', 2) % "% )";
                    ui->blockheight->setText(txt);
                    ui->heightLabel->setText(QObject::tr("Downloading blocks"));
                } else {
                    // If syncing is finished, we may have to remove the ibdskiptxverification
                    // flag from zcash.conf
                    if (getConnection() != nullptr && getConnection()->config->fastsync) {
                        getConnection()->config->fastsync = false;
                        Settings::removeFromZcashConf(Settings::getInstance()->getZcashdConfLocation(), 
                                                        NodeCompat::FASTSYNC_LEGACY_CONF_KEY);
                        Settings::removeFromZcashConf(Settings::getInstance()->getZcashdConfLocation(),
                                                        NodeCompat::FASTSYNC_CONF_KEY);
                    }

                    ui->blockheight->setText(QString::number(blockNumber));
                    ui->heightLabel->setText(QObject::tr("Block height"));
                }
            }

            // Update the status bar
            QString statusText = QString() %
                (isSyncing ? QObject::tr("Syncing") : QObject::tr("Connected")) %
                " (" %
                (Settings::getInstance()->isTestnet() ? QObject::tr("testnet:") : "") %
                QString::number(blockNumber) %
                (isSyncing ? ("/" % QString::number(progress*100, 'f', 2) % "%") : QString()) %
                ")";
            main->statusLabel->setText(statusText);   

            // Update the balances view to show a warning if the node is still syncing
            ui->lblSyncWarning->setVisible(isSyncing);
            ui->lblSyncWarningReceive->setVisible(isSyncing);

            auto zecPrice = Settings::getInstance()->getUSDFromZecAmount(1);
            QString tooltip;
            if (connections > 0) {
                tooltip = QObject::tr("Connected to ycashd");
            }
            else {
                tooltip = QObject::tr("ycashd has no peer connections");
            }
            tooltip = tooltip % "(v " % QString::number(Settings::getInstance()->getZcashdVersion()) % ")";

            if (!zecPrice.isEmpty()) {
                tooltip = "1 " % Settings::getTokenName() % " = " % zecPrice % "\n" % tooltip;
            }
            main->statusLabel->setToolTip(tooltip);
            main->statusIcon->setToolTip(tooltip);
        });

    }, [=, this](QNetworkReply* reply, const json& parsed) {
        // zcashd has probably disappeared.
        this->noConnection();

        // Prevent multiple dialog boxes, because these are called async
        static bool shown = false;
        if (!shown && prevCallSucceeded) { // show error only first time
            shown = true;
            // The node's own words when it answered (an error at HTTP 200 has no network error)
            QString why = reply->errorString();
            if (parsed.is_object() && parsed.count("error") && parsed["error"].is_object() &&
                    parsed["error"].count("message") && parsed["error"]["message"].is_string())
                why = QString::fromStdString(parsed["error"]["message"].get<std::string>());
            QMessageBox::critical(main, QObject::tr("Connection Error"), QObject::tr("There was an error connecting to ycashd. The error was") + ": \n\n"
                + why, QMessageBox::StandardButton::Ok);
            shown = false;
        }

        prevCallSucceeded = false;
    });
}

void Controller::refreshAddresses(const std::function<void(std::optional<bool>)>& next) {
    if (!zrpc->haveConnection()) 
        return noConnection();
    
    auto newzaddresses = new QList<QString>();

    zrpc->fetchZAddresses([=, this](json reply) {
        bool yugen = false;
        for (auto& it : reply.get<json::array_t>()) {   
            auto addr = QString::fromStdString(it.get<json::string_t>());
            newzaddresses->push_back(addr);
            yugen = yugen || Settings::isYugenAddress(addr);
        }

        model->replaceZaddresses(newzaddresses);
        if (next) next(yugen);

        // Refresh the sent and received txs from all these y-addresses
        refreshSentZTrans();
        refreshReceivedZTrans(model->getAllZAddresses());
    }, [=]() { if (next) next(std::nullopt); });

    
    auto newtaddresses = new QList<QString>();
    zrpc->fetchTAddresses([=, this](json reply) {
        pqAddresses.clear();
        for (auto& it : reply.get<json::array_t>()) {   
            auto addr = QString::fromStdString(it.get<json::string_t>());
            if (Settings::isTAddress(addr))
                newtaddresses->push_back(addr);
            else if (Settings::isPQTAddress(addr))
                pqAddresses.push_back(addr);
        }

        model->replaceTaddresses(newtaddresses);
        main->updatePQAddrType();
    });
}

// Function to create the data model and update the views, used below.
void Controller::updateUI(bool anyUnconfirmed) {    
    ui->unconfirmedWarning->setVisible(anyUnconfirmed);

    // Update balances model data, which will update the table too
    balancesTableModel->setNewData(model->getAllBalances(), model->getUTXOs());

    // Update from address
    main->updateFromCombo();
};

// Function to process reply of the listunspent and z_listunspent API calls, used below.
bool Controller::processUnspent(const json& reply, QMap<QString, double>* balancesMap, QList<UnspentOutput>* newUtxos) {
    bool anyUnconfirmed = false;
    for (auto& it : reply.get<json::array_t>()) {
        QString qsAddr = QString::fromStdString(it["address"]);
        auto confirmations = it["confirmations"].get<json::number_unsigned_t>();
        if (confirmations == 0) {
            anyUnconfirmed = true;
        }

        newUtxos->push_back(
            UnspentOutput{ qsAddr, QString::fromStdString(it["txid"]),
                            Settings::getDecimalString(it["amount"].get<json::number_float_t>()),
                            (int)confirmations, it["spendable"].get<json::boolean_t>() });

        (*balancesMap)[qsAddr] = (*balancesMap)[qsAddr] + it["amount"].get<json::number_float_t>();
    }
    return anyUnconfirmed;
};

/**
 * Refresh the turnstile migration status
 */
void Controller::refreshMigration() {
    // Turnstile migration is only supported in zcashd v2.0.5 and above
    if (Settings::getInstance()->getZcashdVersion() < 2000552 ||
        !Settings::getInstance()->isSaplingActive())    // Only if sapling is active
        return;

    zrpc->fetchMigrationStatus([=, this](json reply) {
        this->migrationStatus.available = true;
        this->migrationStatus.enabled   = reply["enabled"].get<json::boolean_t>();
        this->migrationStatus.saplingAddress = QString::fromStdString(reply["destination_address"]);
        this->migrationStatus.unmigrated = QString::fromStdString(reply["unmigrated_amount"]).toDouble();
        this->migrationStatus.migrated = QString::fromStdString(reply["finalized_migrated_amount"]).toDouble();

        QList<QString> ids;
        for (auto& it : reply["migration_txids"].get<json::array_t>()) {
            ids.push_back(QString::fromStdString(it.get<json::string_t>()));
        }
        this->migrationStatus.txids = ids;
    });
}

static double amountIn(const json& reply, const char* key) {
    auto it = reply.find(key);
    return it != reply.end() && it->is_string() ? QString::fromStdString(it->get<std::string>()).toDouble() : 0.0;
}

void Controller::showShieldedBalance() {
    if (balanceReply.is_null()) return;
    const ShieldedText t = shieldedText(balanceReply, *featureGate, Settings::getInstance()->getShowUpcoming(), heldYugen,
                                        { yugenAddress, yellowback->isRestoring(), yellowback->isLocked() });
    ui->balSheilded->setText(t.text);
    ui->balSheilded->setToolTip(t.tip);

    const double total = amountIn(balanceReply, "total") - (t.yugenLeftOut ? amountIn(balanceReply, "yugen") : 0);
    ui->balTotal->setText(Settings::getZECDisplayFormat(total) % t.totalNote);
    ui->balTotal->setToolTip(Settings::getZECDisplayFormat(total) % t.totalNote);
    if (Settings::getInstance()->getZECPrice() > 0) {
        ui->balTotalUsd->setText(Settings::getUSDFromZecAmount(total));
        ui->balTotalUsd->setToolTip(Settings::getUSDFromZecAmount(total) % " (" % Settings::getInstance()->getZECPriceSource() % ")");
    }
}

// The reply gives the amounts of the Yugen account. A node without a Yugen height or helper leaves the
// field out, and one whose account has an error writes 0 beside "yugen_error".
static bool reportsYugen(const json& reply) {
    auto it = reply.find("yugen");
    return it != reply.end() && it->is_string() && reply.find("yugen_error") == reply.end();
}

static bool anyYugen(const json& reply) {
    return amountIn(reply, "yugen") > 0 || amountIn(reply, "yugen_pending") > 0 || amountIn(reply, "yugen_outgoing_pending") > 0;
}

static qint64 zat(double amount) { return qRound64(amount * 1e8); }

// The node finds a Yugen send above the record's height only when it has scanned past that height, so it knows
// every note of the record too. A send with no height (0: ycashd and yewd give one only to a send with change)
// proves nothing: during a rescan it can be an old one, and the 0 left after it a false one.
bool Controller::yugenSendsExplain(double lower) const {
    if (!heldYugen || yugenSendsRound != balanceRound) return false;
    qint64 sent = 0;
    for (const YugenSend& t : yugenSends)
        if (t.height > heldYugen->height) sent += zat(t.amount);
    return sent > 0 && zat(lower) + sent >= zat(heldYugen->amount);
}

// Kept per network and per wallet, like the YED (YellowbackController::saveHeld), and only once the node
// has named the wallet that the balance was asked of.
//
// While the node's Yugen engine scans the chain (a new address after a restore, -rescan), the node answers with
// what it has found so far, and does not say so. An amount below the record therefore replaces it only
//   - when the node lists Yugen sends above the record's height that explain the whole difference, or
//   - when the node, complete and unlocked, has given that same amount at YUGEN_LOWER_BLOCKS different heights
//     (about two hours; counted over restarts, from the start again when the amount changes).
// Until then the record stays and both amounts are shown (shieldedText).
void Controller::updateHeldYugen() {
    const QString wallet = yellowback->walletId(), net = featureGate->network();
    if (wallet.isEmpty() || net.isEmpty()) return;
    const QString key = "yugen/held/" + net + "/" + wallet + "/";
    QSettings s;
    heldYugen.reset();
    if (s.contains(key + "height"))
        heldYugen = HeldYugen{ s.value(key + "amount").toString().toDouble(), s.value(key + "height").toInt() };

    if (balanceHeight < 0) return;
    if (balanceWallet.isEmpty()) balanceWallet = wallet;
    if (balanceWallet != wallet) {      // the node has another wallet than when the balance was asked for
        refreshBalances(balanceHeight);
        return;
    }
    // While syncing the coins may come with a later block, and a locked wallet has not looked at the last ones
    if (yellowback->isRestoring() || yellowback->isLocked() || !reportsYugen(balanceReply) || !featureGate->completeAt(balanceHeight)) return;
    // The node answers 0 without a word also where it has no account to look in (see shieldedText)
    if (!anyYugen(balanceReply) && !yugenAddress.value_or(false)) return;
    const QString amount = QString::number(amountIn(balanceReply, "yugen") + amountIn(balanceReply, "yugen_pending")
                                           + amountIn(balanceReply, "yugen_outgoing_pending"), 'f', 8);
    if (heldYugen && zat(amount.toDouble()) < zat(heldYugen->amount) && !yugenSendsExplain(amount.toDouble())) {
        int blocks = s.value(key + "lower").toString() == amount ? s.value(key + "lowerblocks").toInt() : 0;
        if (blocks == 0 || s.value(key + "lowerheight").toInt() != balanceHeight) {
            s.setValue(key + "lower", amount);
            s.setValue(key + "lowerblocks", ++blocks);
            s.setValue(key + "lowerheight", balanceHeight);
        }
        if (blocks < YUGEN_LOWER_BLOCKS) return;
    }
    for (const char* k : { "lower", "lowerblocks", "lowerheight" })
        if (s.contains(key + k)) s.remove(key + k);
    heldYugen = HeldYugen{ amount.toDouble(), balanceHeight };
    if (s.value(key + "amount").toString() == amount && s.value(key + "height").toInt() == balanceHeight) return;
    s.setValue(key + "amount", amount);
    s.setValue(key + "height", balanceHeight);
}

// The Yugen account stands beside the Sapling balance, with what is in flight, so that a Yugen send
// being bundled never reads as a 0 balance. It is shown where the network has the upgrade and wherever
// the wallet holds something in it, by the node's word or by the last record. The mere presence of the
// "yugen" field says nothing: it follows the node's -yugenprover. An amount that the node does not give
// is the last one seen, or "unknown", never 0.
//
// ycashd and yewd make the account with the wallet's first Yugen address, and until then answer 0 without
// an error: also for a wallet that was restored from its phrase and has money there. So a 0 counts only
// from a wallet with a Yugen address. One that never used Yugen looks the same, and is not told of a loss.
qint64 Controller::sharedBalance(const QList<Multisig::Account>& accounts) {
    qint64 sum = 0;
    for (const auto& a : accounts) sum += a.balance + a.unconfirmed;
    return sum;
}

QString Controller::pqBalanceText(const json& own, qint64 shared) {
    auto amount = [](const json& r) -> std::optional<qint64> {
        if (!r.is_object()) return std::nullopt;
        const auto it = r.find("transparent_pq");
        if (it == r.end() || !it->is_string()) return std::nullopt;
        bool ok = false;
        const double v = QString::fromStdString(it->get<std::string>()).toDouble(&ok);
        if (!ok || v < 0) return std::nullopt;
        return std::optional<qint64>(qRound64(v * 1e8));
    };
    const auto mine = amount(own);
    if (!mine) return QString();
    if (shared < 0) shared = 0;
    QString text = Settings::getZECDisplayFormat((*mine + shared) / 1e8);
    if (shared > 0)
        text += " " + QObject::tr("(of which %1 on shared addresses: needs co-signers, not in the spendable total)")
                          .arg(Settings::getZECDisplayFormat(shared / 1e8));
    return text;
}

Controller::ShieldedText Controller::shieldedText(const json& reply, const FeatureGate& gate, bool showUpcoming,
                                                  const std::optional<HeldYugen>& held, const YugenWallet& wallet) {
    const double sapling = amountIn(reply, "private");
    const double yugen = amountIn(reply, "yugen"), incoming = amountIn(reply, "yugen_pending"), outgoing = amountIn(reply, "yugen_outgoing_pending");
    const QString error = reply.find("yugen_error") != reply.end() && reply["yugen_error"].is_string()
                              ? QString::fromStdString(reply["yugen_error"].get<std::string>()) : QString();

    ShieldedText out;
    out.text = out.tip = Settings::getZECDisplayFormat(sapling);

    const bool any       = anyYugen(reply);
    const bool recorded  = held && (held->amount > 0 || wallet.locked);
    const bool behind    = recorded && (wallet.restoring || (!gate.isComplete() && held->height > gate.tipHeight()));
    const bool holds     = (held && held->amount > 0) || any || reply.find("yugen_error") != reply.end();
    const bool scheduled = gate.state(FeatureGate::YUGEN) == FeatureGate::State::Scheduled;
    const bool active    = gate.isActive(FeatureGate::YUGEN);
    const bool catchingUp = gate.isSyncing() || wallet.restoring;
    // The network has not come to the height: there is nothing to have
    const bool before    = scheduled && gate.blocksLeft(FeatureGate::YUGEN) > 0;
    // While the node is syncing, that it knows of no notes does not say that there are none
    const bool reported  = reportsYugen(reply) && !behind
                           && (any || (before && !recorded) || (wallet.hasAddress.value_or(false) && !wallet.locked && !catchingUp));
    // Less than the record, and not accepted by updateHeldYugen
    const bool lower     = held && zat(yugen + incoming + outgoing) < zat(held->amount);
    const bool noAddress = reportsYugen(reply) && wallet.hasAddress == false && !catchingUp;
    if (!holds && !scheduled && !active && !showUpcoming) return out;

    const QString lastSeen = recorded ? QObject::tr("last seen %1 at height %2").arg(Settings::getZECDisplayFormat(held->amount)).arg(held->height) : QString();
    if (reported && lower) {
        const QString now = Settings::getZECDisplayFormat(yugen + incoming + outgoing);
        out.text += QObject::tr("  + Yugen: the node reports %1; %2").arg(now, lastSeen);
        out.tip = QObject::tr("Sapling: %1\nYugen: the node reports %2; %3. Both with what is on its way.\nThe node may still be looking for "
                              "this wallet's Yugen payments. The lower amount is taken once the node lists a payment that explains it, or "
                              "has reported it for %4 blocks.")
                      .arg(Settings::getZECDisplayFormat(sapling), now, lastSeen).arg(YUGEN_LOWER_BLOCKS);
        out.totalNote = QObject::tr(" (Yugen as the node reports it)");
    } else if (reported) {
        const QString asOf = any && wallet.locked ? QObject::tr(" as of the last unlock") : QString();
        out.text += QObject::tr("  + Yugen %1").arg(Settings::getZECDisplayFormat(yugen));
        if (outgoing > 0)
            out.text += QObject::tr(" (outgoing pending %1)").arg(Settings::getZECDisplayFormat(outgoing));
        out.text += asOf;
        out.tip = QObject::tr("Sapling: %1\nYugen: %2\nYugen incoming, not yet spendable: %3\nYugen outgoing pending (a send being bundled or not yet mined): %4")
                      .arg(Settings::getZECDisplayFormat(sapling), Settings::getZECDisplayFormat(yugen) + asOf,
                           Settings::getZECDisplayFormat(incoming), Settings::getZECDisplayFormat(outgoing));
        if (!asOf.isEmpty()) out.totalNote = QObject::tr(" (Yugen as of the last unlock)");
    } else if (recorded) {
        out.text += QObject::tr("  + Yugen %1").arg(lastSeen);
        out.tip = QObject::tr("Sapling: %1\nYugen: %2, with what was on its way then")
                      .arg(Settings::getZECDisplayFormat(sapling), lastSeen);
        out.totalNote = QObject::tr(" (without Yugen)");
    } else if (error.isEmpty() && !active && (before || !scheduled)) {
        out.text += QObject::tr("  + Yugen");
        out.tip = QObject::tr("Sapling: %1").arg(Settings::getZECDisplayFormat(sapling));
    } else if (noAddress) {
        out.text += QObject::tr("  + Yugen (no address yet)");
        out.tip = QObject::tr("Sapling: %1\nYugen: this wallet has no address yet. One restored from its phrase shows what it holds in Yugen "
                              "once it has its address again.").arg(Settings::getZECDisplayFormat(sapling));
    } else {
        out.text += QObject::tr("  + Yugen unknown");
        out.tip = QObject::tr("Sapling: %1\nYugen: unknown").arg(Settings::getZECDisplayFormat(sapling));
        out.totalNote = QObject::tr(" (without Yugen)");
    }
    out.yugenLeftOut = !reported;
    if (scheduled) {
        out.text += QObject::tr(" (from height %1)").arg(gate.height(FeatureGate::YUGEN));
        out.tip  += QObject::tr("\nYugen starts at %1").arg(gate.countdown(FeatureGate::YUGEN));
    } else if (gate.state(FeatureGate::YUGEN) == FeatureGate::State::NotSet) {
        out.text += QObject::tr(" (not scheduled on this network)");
        if (holds) out.tip += QObject::tr("\nYugen is not active on this network: the balance is shown read-only");
    }
    if (wallet.restoring && reportsYugen(reply))
        out.tip += QObject::tr("\nThe wallet is still being restored");
    else if (behind)
        out.tip += QObject::tr("\nThis node is still syncing and has not come to that height yet");
    else if (!reported && reportsYugen(reply) && gate.isSyncing())
        out.tip += QObject::tr("\nThis node is still syncing");
    else if (!reported && noAddress && recorded)
        out.tip += QObject::tr("\nThis node has no Yugen address of this wallet yet. The balance is read again once it has one");
    else if (wallet.locked && reportsYugen(reply) && !noAddress)
        out.tip += QObject::tr("\nThe wallet is locked: the node looks for Yugen payments again once it is unlocked");
    else if (!reported && error.isEmpty() && !reportsYugen(reply) && (active || recorded))
        out.tip += QObject::tr("\nThis node reports no Yugen account");
    if (!error.isEmpty())
        out.tip += QObject::tr("\nYugen account: %1").arg(error);
    return out;
}

void Controller::refreshBalances(int height) {
    if (!zrpc->haveConnection()) 
        return noConnection();

    // 1. Get the Balances, after the addresses: whether the wallet has a Yugen one tells what a Yugen balance of 0 means
    balanceHeight = -1;
    balanceAsked  = height;
    balanceWallet.clear();
    const int round = ++balanceRound;
    refreshAddresses([=, this](std::optional<bool> hasYugenAddress) {
        if (round != balanceRound) return;
        zrpc->fetchBalance([=, this](json reply) {
            if (round != balanceRound) return;      // a newer one is asked for, or here already
            auto balT = QString::fromStdString(reply["transparent"]).toDouble();

            balanceReply  = reply;
            balanceHeight = height;
            yugenAddress  = hasYugenAddress;
            updateHeldYugen();
            showShieldedBalance();
            ui->balTransparent->setText(Settings::getZECDisplayFormat(balT));
            ui->balTransparent->setToolTip(Settings::getZECDisplayFormat(balT));
            // only the addresses the shared-address tab lists, never other watch-only coins
            const qint64 shared = main->multisigTab != nullptr ? sharedBalance(main->multisigTab->accounts()) : 0;
            main->setPqBalanceText(pqBalanceText(reply, shared));
        });
    });

    refreshTransactions();      // its Yugen sends tell whether a lower Yugen balance is right

    // 2. Get the UTXOs
    // First, create a new UTXO list. It will be replacing the existing list when everything is processed.
    auto newUtxos = new QList<UnspentOutput>();
    auto newBalances = new QMap<QString, double>();

    // Call the Transparent and Z unspent APIs serially and then, once they're done, update the UI
    zrpc->fetchTransparentUnspent([=, this](json reply, const QSet<QString>& own) {
        auto anyTUnconfirmed = processUnspent(reply, newBalances, newUtxos);
        const auto newPQCoins = PqSpend::readCoins(reply, own);

        zrpc->fetchZUnspent([=, this](json reply) {
            auto anyZUnconfirmed = processUnspent(reply, newBalances, newUtxos);

            if (round != balanceRound) {
                delete newBalances;
                delete newUtxos;
                return;
            }

            // Swap out the balances and UTXOs
            model->replaceBalances(newBalances);
            model->replaceUTXOs(newUtxos);
            pqCoins = newPQCoins;
            refreshCoinbaseStep();
            main->updatePQAddrType();

            updateUI(anyTUnconfirmed || anyZUnconfirmed);

            main->balancesReady();
        });        
    });
}

void Controller::refreshTransactions() {    
    if (!zrpc->haveConnection()) 
        return noConnection();

    zrpc->fetchTransactions([=, this, round = balanceRound](json reply) {
        QList<TransactionItem> txdata;
        QList<YugenSend> sends;

        for (auto& it : reply.get<json::array_t>()) {  
            const QString category = ZcashdRPC::textOf(it, "category"), txid = ZcashdRPC::textOf(it, "txid");
            const auto    amount   = ZcashdRPC::numberOf(it, "amount");
            if (txid.isEmpty() || !amount) continue;        // not a row
            const double  fee      = ZcashdRPC::numberOf(it, "fee").value_or(0);
            const bool    yugen    = ZcashdRPC::textOf(it, "pool") == "yugen";
            if (yugen && category == "send")
                sends.push_back({ qAbs(*amount) + qAbs(fee), (int)ZcashdRPC::numberOf(it, "blockheight").value_or(0) });

            // A payment to the wallet's Yugen address comes with those to its Sapling addresses
            if (yugen && category == "receive" && Settings::getInstance()->getSaveZtxs()) continue;

            const QString address = ZcashdRPC::textOf(it, "address");

            TransactionItem tx{ category, ZcashdRPC::timeOf(it), address, txid, *amount + fee,
                static_cast<long>(ZcashdRPC::numberOf(it, "confirmations").value_or(0)),
                "", "" };

            txdata.push_back(tx);
            if (!address.isEmpty())
                model->markAddressUsed(address);
        }

        // Update model data, which updates the table view
        transactionsTableModel->addTData(txdata);        

        if (round != balanceRound) return;
        yugenSends      = sends;
        yugenSendsRound = round;
        updateHeldYugen();
        showShieldedBalance();
    });
}

// Read sent Z transactions from the file.
void Controller::refreshSentZTrans() {
    if (!zrpc->haveConnection()) 
        return noConnection();

    auto sentZTxs = SentTxStore::readSentTxFile();

    // If there are no sent z txs, then empty the table. 
    // This happens when you clear history.
    if (sentZTxs.isEmpty()) {
        transactionsTableModel->addZSentData(sentZTxs);
        return;
    }

    QList<QString> txids;

    for (auto sentTx: sentZTxs) {
        txids.push_back(sentTx.txid);
    }

    // Look up all the txids to get the confirmation count for them. 
    zrpc->fetchReceivedTTrans(txids, sentZTxs, [=, this](auto newSentZTxs) {
        transactionsTableModel->addZSentData(newSentZTxs);
    });
}

void Controller::addNewTxToWatch(const QString& newOpid, WatchedTx wtx) {    
    watchingOps.insert(newOpid, wtx);

    watchTxStatus();
}

/**
 * Execute a transaction with the standard UI. i.e., standard status bar message and standard error
 * handling
 */
void Controller::executeStandardUITransaction(Tx tx) {
    executeTransaction(tx, 
        [=, this](QString opid) {
            ui->statusBar->showMessage(QObject::tr("Computing Tx: ") % opid);
        },
        [=, this](QString, QString txid) { 
            showSent(tx, txid);
        },
        [=, this](QString opid, QString errStr) {
            ui->statusBar->showMessage(QObject::tr(" Tx ") % opid % QObject::tr(" failed"), 15 * 1000);

            if (!opid.isEmpty())
                errStr = QObject::tr("The transaction with id ") % opid % QObject::tr(" failed. The error was") + ":\n\n" + errStr; 

            QMessageBox::critical(main, QObject::tr("Transaction Error"), errStr, QMessageBox::Ok);            
        }
    );
}


// Execute a transaction!
void Controller::executeTransaction(Tx tx, 
        const std::function<void(QString opid)> submitted,
        const std::function<void(QString opid, QString txid)> computed,
        const std::function<void(QString opid, QString errStr)> error,
        const std::function<void(const json&)> answered) {
    // First, create the json params
    json params = json::array();
    if (tx.call == Tx::SendMany)
        fillTxJsonParams(params, tx);
    else
        params = PqSpend::params(tx);
    std::cout << std::setw(2) << params << std::endl;

    zrpc->sendZTransaction(params, [=, this](const json& reply) {
        QString opid = PqSpend::opidOf(reply);
        // Nothing to watch: whether it was sent is not known
        if (opid.isEmpty())
            return error("", QObject::tr("The node's answer names no operation. Look at the Transactions tab before you send again."));
        if (answered) answered(reply);

        // And then start monitoring the transaction
        addNewTxToWatch( opid, WatchedTx { opid, tx, computed, error} );
        submitted(opid);
    },
    [=, this](QString errStr) {
        error("", errStr);
    }, PqSpend::method(tx));
}

void Controller::showSent(const Tx& tx, const QString& txid, std::optional<double> moved) {
    const QString sent = Settings::txidStatusMessage + " " + txid +
        (moved ? " " + QObject::tr("(%1 moved)").arg(Settings::getZECDisplayFormat(*moved)) : QString());
    ui->statusBar->showMessage(sent);
    if (!Settings::isPQTAddress(tx.fromAddr)) return;
    zrpc->fetchTransaction(txid, [=, this](const json& reply) {
        if (ui->statusBar->currentMessage() != sent) return;     // something newer is said there
        if (const auto fee = PqSpend::feeOf(reply))
            ui->statusBar->showMessage(sent % " " % QObject::tr("(fee %1)").arg(Settings::getZECDisplayFormat(*fee)));
    });
}


void Controller::watchTxStatus() {
    if (!zrpc->haveConnection()) 
        return noConnection();

    zrpc->fetchOpStatus([=, this](const json& reply) {
        QString pendingNote;   // a Yugen send waiting for the payee's record (ruling 16)
        // There's an array for each item in the status
        for (auto& it : reply.get<json::array_t>()) {  
            // If we were watching this Tx and its status became "success", then we'll show a status bar alert
            QString id = QString::fromStdString(it["id"]);
            if (watchingOps.contains(id)) {
                // And if it ended up successful
                QString status = QString::fromStdString(it["status"]);
                main->loadingLabel->setVisible(false);

                if (status == "success") {
                    auto txid = QString::fromStdString(it["result"]["txid"]);
                    
                    SentTxStore::addToSentTx(watchingOps[id].tx, txid);

                    auto wtx = watchingOps[id];
                    watchingOps.remove(id);
                    wtx.completed(id, txid);

                    // Refresh balances to show unconfirmed balances                    
                    refresh(true);
                } else if (status == "failed") {
                    // If it failed, then we'll actually show a warning. 
                    auto errorMsg = QString::fromStdString(it["error"]["message"]);

                    auto wtx = watchingOps[id];
                    watchingOps.remove(id);
                    wtx.error(id, errorMsg);
                } else if (status == "pending" && it.find("pending") != it.end()) {
                    // A Yugen send waits for the payee's record to be served (ruling 16); the node asks again
                    pendingNote = QObject::tr("\nYugen payment pending: ") + QString::fromStdString(it["pending"].get<std::string>());
                }
            }

            if (watchingOps.isEmpty()) {
                txTimer->start(Settings::updateSpeed);
            } else {
                txTimer->start(Settings::quickUpdateSpeed);
            }
        }

        // If there is some op that we are watching, then show the loading bar, otherwise hide it
        if (watchingOps.empty()) {
            main->loadingLabel->setVisible(false);
        } else {
            main->loadingLabel->setVisible(true);
            main->loadingLabel->setToolTip(QString::number(watchingOps.size()) + QObject::tr(" tx computing. This can take several minutes.") + pendingNote);
        }
    });
}

void Controller::checkForUpdate(bool silent) {
    if (!zrpc->haveConnection()) 
        return noConnection();

    QUrl ghURL("https://api.github.com/repos/YcashFoundation/yecwallet/releases");

    QNetworkRequest req;
    req.setUrl(ghURL);
    
    QNetworkReply *reply = getConnection()->restclient->get(req);

    QObject::connect(reply, &QNetworkReply::finished, [=, this] {
        reply->deleteLater();

        try {
            if (reply->error() == QNetworkReply::NoError) {

                auto releases = QJsonDocument::fromJson(reply->readAll()).array();
                QVersionNumber maxVersion(0, 0, 0);

                for (QJsonValue rel : releases) {
                    if (!rel.toObject().contains("tag_name"))
                        continue;

                    QString tag = rel.toObject()["tag_name"].toString();
                    if (tag.startsWith("v"))
                        tag = tag.right(tag.length() - 1);

                    if (!tag.isEmpty()) {
                        auto v = QVersionNumber::fromString(tag);
                        if (v > maxVersion)
                            maxVersion = v;
                    }
                }

                auto currentVersion = QVersionNumber::fromString(APP_VERSION);
                
                // Get the max version that the user has hidden updates for
                QSettings s;
                auto maxHiddenVersion = QVersionNumber::fromString(s.value("update/lastversion", "0.0.0").toString());

                qDebug() << "Version check: Current " << currentVersion << ", Available " << maxVersion;

                if (maxVersion > currentVersion && (!silent || maxVersion > maxHiddenVersion)) {
                    auto ans = QMessageBox::information(main, QObject::tr("Update Available"), 
                        QObject::tr("A new release v%1 is available! You have v%2.\n\nWould you like to visit the releases page?")
                            .arg(maxVersion.toString())
                            .arg(currentVersion.toString()),
                        QMessageBox::Yes, QMessageBox::Cancel);
                    if (ans == QMessageBox::Yes) {
                        QDesktopServices::openUrl(QUrl("https://github.com/YcashFoundation/yecwallet/releases"));
                    } else {
                        // If the user selects cancel, don't bother them again for this version
                        s.setValue("update/lastversion", maxVersion.toString());
                    }
                } else {
                    if (!silent) {
                        QMessageBox::information(main, QObject::tr("No updates available"), 
                            QObject::tr("You already have the latest release v%1")
                                .arg(currentVersion.toString()));
                    }
                } 
            }
        }
        catch (...) {
            // If anything at all goes wrong, just set the price to 0 and move on.
            qDebug() << QString("Caught something nasty");
        }       
    });
}

// Get the YEC->USD price from coingecko using their API
void Controller::refreshZECPrice() {
    if (!zrpc->haveConnection())
        return noConnection();

    QUrl cgURL("https://api.coingecko.com/api/v3/simple/price");

    QUrlQuery query;
    query.addQueryItem("ids", "ycash");
    query.addQueryItem("vs_currencies", "USD");

    cgURL.setQuery(query.query());

    QNetworkRequest req;
    req.setUrl(cgURL);
    
    QNetworkReply *reply = getConnection()->restclient->get(req);

    QObject::connect(reply, &QNetworkReply::finished, [=, this] {
        reply->deleteLater();

        try {
            if (reply->error() != QNetworkReply::NoError) {
                auto parsed = json::parse(reply->readAll(), nullptr, false);
                if (!parsed.is_discarded() && !parsed["error"]["message"].is_null()) {
                    qDebug() << QString::fromStdString(parsed["error"]["message"]);    
                } else {
                    qDebug() << reply->errorString();
                }
                Settings::getInstance()->setZECPrice(0);
                return;
            } 

            auto all = reply->readAll();
            auto parsed = json::parse(all, nullptr, false);
            if (parsed.is_discarded()) {
                Settings::getInstance()->setZECPrice(0);
                return;
            }

            const json& ycash_usd_price = parsed["ycash"]["usd"];
            Settings::getInstance()->setCoinGeckoPrice(ycash_usd_price.get<json::number_float_t>());   // a fallback: the Yellowback price wins while fresh
            return;
        } catch (...) {
            // If anything at all goes wrong, just set the price to 0 and move on.
            qDebug() << QString("Caught something nasty");
        }

        // If nothing, then set the price to 0;
        Settings::getInstance()->setZECPrice(0);
    });
}

void Controller::shutdownZcashd() {
    // Shutdown embedded zcashd if it was started
    if (ezcashd == nullptr || ezcashd->processId() == 0 || !zrpc->haveConnection()) {
        // No zcashd running internally, just return
        return;
    }

    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "someid"},
        {"method", "stop"}
    };
    
    getConnection()->doRPCWithDefaultErrorHandling(payload, [=, this](auto) {});
    getConnection()->shutdown();

    QDialog d(main);
    Ui_ConnectionDialog connD;
    connD.setupUi(&d);
    connD.topIcon->setBasePixmap(QIcon(":/icons/res/icon.ico").pixmap(256, 256));
    connD.status->setText(QObject::tr("Please wait for YecWallet to exit"));
    connD.statusDetail->setText(QObject::tr("Waiting for ycashd to exit"));

    QTimer waiter(main);

    // We capture by reference all the local variables because of the d.exec() 
    // below, which blocks this function until we exit. 
    int waitCount = 0;
    QObject::connect(&waiter, &QTimer::timeout, [&] () {
        waitCount++;

        if ((ezcashd->atEnd() && ezcashd->processId() == 0) ||
            waitCount > 30 || 
            getConnection()->config->zcashDaemon)  {   // If zcashd is daemon, then we don't have to do anything else
            qDebug() << "Ended";
            waiter.stop();
            QTimer::singleShot(1000, [&]() { d.accept(); });
        } else {
            qDebug() << "Not ended, continuing to wait...";
        }
    });
    waiter.start(1000);

    // Wait for the zcash process to exit.
    if (!Settings::getInstance()->isHeadless()) {
        d.exec(); 
    } else {
        while (waiter.isActive()) {
            QCoreApplication::processEvents();

            QThread::sleep(1);
        }
    }
}

void Controller::forgetPostQuantum() {
    pqAddresses.clear();
    pqCoins.clear();
    coinbaseStep.reset();
}

bool Controller::isSaplingClosed() const {
    const auto rule = featureGate->saplingNoDeposit();
    return rule && rule->nextblock;
}

// Asked only while it decides something: an address with mining rewards alone, and the rule not known to have changed
void Controller::refreshCoinbaseStep() {
    if (coinbaseStep.value_or(0) > 0) return;
    const bool needed = std::any_of(pqCoins.begin(), pqCoins.end(), [](const PqSpend::Coins& c) { return c.rewards > 0 && c.other <= 0; });
    if (needed) zrpc->fetchCoinbaseStep([=, this](std::optional<int> step) { coinbaseStep = step; });
}

void Controller::readPQCoins(const QString& addr, const std::function<void(const PqSpend::Coins&)>& cb, const std::function<void(QString)>& err) {
    zrpc->fetchTransparentUnspent([=](const json& reply, const QSet<QString>& own) { cb(PqSpend::readCoins(reply, own).value(addr)); }, err);
}

PqSpend::Actions Controller::pqActions(const QString& addr) {
    return PqSpend::actions(pqCoins.value(addr), coinbaseStep, isSaplingClosed(), !getDefaultSaplingAddress().isEmpty());
}

/** 
 * Get a Sapling address from the user's wallet
 */ 
QString Controller::getDefaultSaplingAddress() {
    for (QString addr: model->getAllZAddresses()) {
        if (Settings::getInstance()->isSaplingAddress(addr))
            return addr;
    }

    return QString();
}

QString Controller::getDefaultTAddress() {
    if (model->getAllTAddresses().length() > 0)
        return model->getAllTAddresses().at(0);
    else 
        return QString();
}
