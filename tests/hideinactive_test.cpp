// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

// Offline QTest for what the wallet shows of an upgrade its network does not have, has scheduled, or
// has active. A real MainWindow under QT_QPA_PLATFORM=offscreen connects to a loopback mock ycashd,
// with a scratch HOME (its own ycash.conf, settings and address book).
//
// The realNode case does the same against a node of the caller's: set HIDEINACTIVE_CONF to its
// ycash.conf and HIDEINACTIVE_EXPECT to "none" (no Vault height) or "vault" (scheduled or active).

#include <QtTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "addressbook.h"
#include "connection.h"
#include "controller.h"
#include "featuregate.h"
#include "mainwindow.h"
#include "settings.h"
#include "ui_mainwindow.h"
#include "yellowbackcontroller.h"
#include "yellowbackrpc.h"
#include "yellowbacktab.h"

using json  = nlohmann::json;
using State = FeatureGate::State;

static const QString B58(50, '2');
static const QString B32(60, 'q');

struct MockNode {
    QTcpServer              server;
    QStringList             methods;
    QMap<QString, json>     results;     // a method that is not here is "Method not found"
    QString                 holdMethod;  // the replies to this one wait in `held`
    QList<std::function<void()>> held;

    MockNode() {
        server.listen(QHostAddress::LocalHost, 0);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this]() {
            while (auto sock = server.nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [this, sock, buf]() {
                    *buf += sock->readAll();
                    const int end = buf->indexOf("\r\n\r\n");
                    if (end < 0) return;
                    int length = 0;
                    for (const QByteArray& line : buf->left(end).split('\n'))
                        if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
                    if (buf->size() < end + 4 + length) return;
                    answer(sock, buf->mid(end + 4, length));
                    buf->clear();
                });
            }
        });
        results["z_gettotalbalance"] = { {"transparent", "1.50"}, {"private", "2.00"}, {"total", "3.50"} };
        results["getwalletinfo"]     = { {"mnemonic_seedfp", std::string(64, 'a')}, {"yed_held", false}, {"yed_unlocked", false} };
        for (const char* m : { "z_listreceivedbyaddress", "listunspent", "z_listunspent", "z_listaddresses", "getaddressesbyaccount", "listtransactions" })
            results[m] = json::array();
        results["z_getmigrationstatus"] = { {"enabled", false}, {"destination_address", ""}, {"unmigrated_amount", "0.00"},
                                            {"finalized_migrated_amount", "0.00"}, {"migration_txids", json::array()} };
    }

    void answer(QTcpSocket* sock, const QByteArray& body) {
        const QString m = QString::fromStdString(json::parse(body.toStdString()).value("method", std::string()));
        methods << m;
        const bool ok = results.contains(m);
        const json reply = ok
            ? json{ {"result", results[m]}, {"error", nullptr}, {"id", "someid"} }
            : json{ {"result", nullptr}, {"error", { {"code", -32601}, {"message", "Method not found"} }}, {"id", "someid"} };
        const QByteArray out = QByteArray::fromStdString(reply.dump());
        auto send = [=]() {
            sock->write(QByteArray("HTTP/1.1 ") + (ok ? "200 OK" : "404 Not Found") +
                        "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\n\r\n" + out);
            sock->disconnectFromHost();
        };
        if (m == holdMethod) held << send;
        else send();
    }

    // The wallet's Yugen account: ycashd and yewd make it with the first Yugen address. Without one they
    // answer the same 0 for the field.
    void yugen(const char* amount, bool account = true) {
        results["z_listaddresses"] = account ? json::array({ "yqrf1" + std::string(60, 'q') }) : json::array();
        json& b = results["z_gettotalbalance"];
        b["yugen"] = amount;
        b["yugen_pending"] = b["yugen_outgoing_pending"] = "0.00";
        b["total"] = QString::number(3.5 + QString(amount).toDouble(), 'f', 8).toStdString();
    }

    int yedCalls() const {
        int n = 0;
        for (const QString& m : methods) n += m.startsWith("yed_") || m.startsWith("vault_") || m.startsWith("set_");
        return n;
    }

    // Only the upgrades named here, at these heights
    void chain(int blocks, const QMap<QString, int>& heights) {
        static const QMap<QString, std::string> ids = { { "PQReady", "50515231" }, { "Vault", "6d5b7a31" }, { "Yugen", "59474e30" } };
        json upgrades = json::object();
        std::string next = "374d694f";
        int nextAt = 0;
        for (auto it = heights.begin(); it != heights.end(); ++it) {
            upgrades[ids[it.key()]] = { {"name", it.key().toStdString()}, {"activationheight", it.value()}, {"status", blocks >= it.value() ? "active" : "pending"} };
            if (blocks + 1 >= it.value() && it.value() >= nextAt) { next = ids[it.key()]; nextAt = it.value(); }
        }
        results["getblockchaininfo"] = { {"chain", "regtest"}, {"blocks", blocks}, {"headers", blocks}, {"verificationprogress", 1.0},
                                         {"upgrades", upgrades}, {"consensus", { {"chaintip", next}, {"nextblock", next} }} };
        results["getinfo"] = { {"version", 6250050}, {"blocks", blocks}, {"connections", 1}, {"testnet", false} };

        using namespace YellowbackRpc;
        for (const char* m : { GETINFO, GETBALANCE, LISTPOSITIONS }) results.remove(m);
        if (!heights.contains("Vault")) return;
        const int at = heights["Vault"];
        const json up = { {Upgrade::NAME, "Vault"}, {Upgrade::BRANCH_ID, "6d5b7a31"}, {Upgrade::STATUS, blocks >= at ? "active" : "pending"},
                          {Upgrade::ACTIVATION_HEIGHT, at}, {Upgrade::HEIGHT, blocks} };
        results[GETINFO] = { {Info::ENABLED, true}, {Info::RPCVERSION, RPC_VERSION}, {Info::NETWORK, "regtest"}, {Info::HEIGHT, blocks},
                             {Info::CHAIN_HEIGHT, blocks}, {Info::HEALTHY, true}, {Info::UPGRADE, up} };
        results[GETBALANCE]    = { {Balance::CONFIRMED_CENTS, 0}, {Balance::UNCONFIRMED_CENTS, 0} };
        results[LISTPOSITIONS] = json::array();
    }
};

class HideInactiveTest : public QObject {
    Q_OBJECT

    QTemporaryDir                 home;
    std::unique_ptr<MockNode>     node;
    std::unique_ptr<MainWindow>   w;

    void writeConf(const QByteArray& conf) {
        // Where the wallet looks for ycash.conf on each platform (ConnectionLoader)
        for (const char* dir : { "Library/Application Support/Ycash", ".ycash" }) {
            QDir(home.path()).mkpath(dir);
            QFile f(home.filePath(QString(dir) + "/ycash.conf"));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(conf);
        }
    }

    void open() {
        writeConf("rpcuser=u\nrpcpassword=p\nrpcport=" + QByteArray::number(node->server.serverPort()) + "\n");
        w = std::make_unique<MainWindow>();
        w->show();
    }

    // The wallet has one window for the life of the process and frees it only on exit. So a case leaves
    // its window behind, hidden and with its connection shut down, instead of deleting it.
    void close() {
        if (!w) return;
        w->getRPC()->getConnection()->shutdown();
        w->hide();
        w.release();
    }

    FeatureGate&          gate() { return *w->getRPC()->getFeatureGate(); }
    YellowbackController& yb()   { return *w->getRPC()->getYellowback(); }
    void                  tick() { w->getRPC()->refresh(); }
    bool                  hasTab() { return w->ui->tabWidget->indexOf(w->yellowbackTab) != -1; }
    bool                  hasRows() { return w->balYed->isVisible() && w->balVaultCollateral->isVisible(); }
    QString               shielded() { return w->ui->balSheilded->text(); }
    QString               shieldedTip() { return w->ui->balSheilded->toolTip(); }
    QString               total() { return w->ui->balTotal->text(); }
    // One refresh at the height `tip`, until the wallet has taken its last reply
    void block(int tip, const QMap<QString, int>& heights) {
        const json yed = node->results["yed_getbalance"], vaults = node->results["yed_listpositions"];
        node->chain(tip, heights);
        if (heights.contains("Vault") && !yed.is_null()) { node->results["yed_getbalance"] = yed; node->results["yed_listpositions"] = vaults; }
        tick();
        QTRY_COMPARE(gate().tipHeight(), tip);
        QTest::qWait(100);
    }
    static QString yugenRecord(const char* what) { return QSettings().value(QString("yugen/held/regtest/aaaaaaaaaaaaaaaa/") + what).toString(); }
    static QString yedRecord(const char* what) { return QSettings().value(QString("yellowback/held/regtest/aaaaaaaaaaaaaaaa/") + what).toString(); }
    QString               refusal(const QString& to) {
        Tx tx;
        tx.fromAddr = "s1" + QString(33, '3');
        tx.toAddrs << ToFields{ to, 1.0, "", "" };
        tx.fee = 0.00001;
        return w->doSendTxValidations(tx);
    }
    QString banner() {
        auto label = w->yellowbackTab->findChild<QLabel*>("lblBanner"), status = w->yellowbackTab->findChild<QLabel*>("lblStatus");
        return (label->isHidden() ? QString() : label->text()) + "|" + (status->isHidden() ? QString() : status->text());
    }
    QString tabLabel(const char* name) { return w->yellowbackTab->findChild<QLabel*>(name)->text(); }
    bool canSendYed() { return w->yellowbackTab->findChild<QPushButton*>("btnSend")->isEnabled(); }

private slots:
    void initTestCase() {
        QVERIFY(home.isValid());
        qputenv("HOME", home.path().toUtf8());
        qputenv("YECWALLET_TEST_ISOLATE", "1");
        QCOMPARE(QDir::homePath(), home.path());
        QCoreApplication::setOrganizationName("yecwallet-test");
        QCoreApplication::setApplicationName("hideinactive_test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, home.path());
        // The loader only looks whether the parameter files exist, and downloads them if not
        for (const char* dir : { "Library/Application Support/ZcashParams", ".zcash-params" }) {
            QDir(home.path()).mkpath(dir);
            for (const char* f : { "sapling-output.params", "sapling-spend.params", "sprout-groth16.params" }) {
                QFile p(home.filePath(QString(dir) + "/" + f));
                QVERIFY(p.open(QIODevice::WriteOnly));
            }
        }
        Settings::init();
        Settings::getInstance()->setHeadless(true);
    }

    void init() {
        QSettings().clear();
        Settings::getInstance()->setAllowFetchPrices(false);
        Settings::getInstance()->setCheckForUpdates(false);
        node = std::make_unique<MockNode>();
    }

    void cleanup() {
        close();
        node.reset();
    }

    // Only PQREADY: nothing of Yellowback or Yugen, and the node is not asked for either
    void pqreadyOnly() {
        node->chain(5, { { "PQReady", 110 } });
        // A node started with the Yugen helpers reports the field without the upgrade
        node->results["z_gettotalbalance"] = { {"transparent", "1.50"}, {"private", "2.00"}, {"total", "3.50"}, {"yugen", "0.00"},
                                               {"yugen_pending", "0.00"}, {"yugen_outgoing_pending", "0.00"} };
        open();
        QVERIFY(!hasTab());
        QVERIFY(!hasRows());
        QTRY_VERIFY(gate().state(FeatureGate::VAULT) == State::NotSet);
        QTRY_VERIFY(node->methods.contains("getwalletinfo"));
        QTRY_VERIFY(!shielded().isEmpty());
        tick();
        QTest::qWait(100);
        QVERIFY(!hasTab());
        QVERIFY(!hasRows());
        QVERIFY2(!shielded().contains("Yugen"), qPrintable(shielded()));
        QCOMPARE(node->yedCalls(), 0);
        yb().refresh(true);
        yb().onConnected();
        QTest::qWait(50);
        QCOMPARE(node->yedCalls(), 0);

        QCOMPARE(refusal("yqrf1" + B32), QString("This is a Yugen address. Yugen is not active on this network, so it cannot be paid yet."));
        QCOMPARE(refusal("yrf" + B58), QString("This is a YED address (Yellowback). Yellowback is not active on this network."));
        QVERIFY(refusal("rqf" + B58).contains("start at height 110"));
        QCOMPARE(refusal("s1" + QString(33, '3')), QString());
        QVERIFY(refusal("hello").contains("Invalid"));

        node->chain(110, { { "PQReady", 110 } });
        tick();
        QTRY_COMPARE(refusal("rqf" + B58), QString());
    }

    // The node is started again with Vault, then Yugen, while the wallet stays open
    void upgradesArriveWithoutARestart() {
        node->chain(140, { { "PQReady", 110 } });
        open();
        QTRY_VERIFY(gate().state(FeatureGate::VAULT) == State::NotSet);
        QVERIFY(!hasTab());

        node->chain(140, { { "PQReady", 110 }, { "Vault", 150 } });
        tick();                                                                 // one refresh, the same tip
        QTRY_VERIFY(hasTab());
        QCOMPARE(w->ui->tabWidget->indexOf(w->yellowbackTab), 4);
        QTRY_VERIFY(yb().isAvailable());
        QVERIFY(hasRows());
        QVERIFY2(banner().contains("activates at height 150 (about 10 blocks, around "), qPrintable(banner()));
        QVERIFY(w->balYed->text().contains("(from height 150)"));
        QVERIFY(!canSendYed());
        QVERIFY(refusal("yrf" + B58).contains("sent from the Yellowback tab"));

        // ycashd's Yellowback index has no block before the height: not reported as a fault
        node->results["yed_getinfo"][YellowbackRpc::Info::HEIGHT] = -1;
        yb().refresh(true);
        QTRY_VERIFY(!yb().isAvailable());
        QVERIFY2(banner().contains("activates at height 150") && !banner().contains("index"), qPrintable(banner()));
        node->chain(149, { { "PQReady", 110 }, { "Vault", 150 } });
        node->results["yed_getinfo"][YellowbackRpc::Info::HEIGHT] = -1;
        tick();
        QTRY_VERIFY2(banner().contains("activates with the next block, height 150"), qPrintable(banner()));
        QVERIFY(!canSendYed());

        node->chain(149, { { "PQReady", 110 }, { "Vault", 150 } });             // the next block is Vault's
        yb().refresh(true);
        tick();
        QTRY_VERIFY(canSendYed());
        node->chain(150, { { "PQReady", 110 }, { "Vault", 150 } });
        tick();
        QTRY_VERIFY(yb().upgradeActive());
        QVERIFY(canSendYed());
        QVERIFY(!w->balYed->text().contains("from height"));

        node->chain(140, { { "PQReady", 110 }, { "Vault", 150 } });             // a reorganisation below the height
        tick();
        QTRY_VERIFY(!canSendYed());
        QVERIFY(hasTab());
        QVERIFY(banner().contains("activates at height 150"));

        node->chain(150, { { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 208 } });
        tick();
        QTRY_VERIFY2(shielded().contains("+ Yugen") && shielded().contains("(from height 208)"), qPrintable(shielded()));
        QVERIFY(refusal("yqrf1" + B32).contains("Yugen starts at height 208 (about 58 blocks"));
        node->chain(207, { { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 208 } });
        tick();
        QTRY_COMPARE(refusal("yqrf1" + B32), QString());
    }

    // The console tab of the bundled node stays the last one
    void tabOrder() {
        node->chain(5, { { "PQReady", 110 } });
        open();
        QTRY_VERIFY(gate().state(FeatureGate::VAULT) == State::NotSet);
        w->ui->tabWidget->addTab(w->zcashdtab, "ycashd");
        w->ui->tabWidget->setCurrentWidget(w->zcashdtab);
        node->chain(5, { { "PQReady", 110 }, { "Vault", 150 } });
        tick();
        QTRY_VERIFY(hasTab());
        QCOMPARE(w->ui->tabWidget->indexOf(w->yellowbackTab), 4);
        QCOMPARE(w->ui->tabWidget->indexOf(w->zcashdtab), 5);
        QCOMPARE(w->ui->tabWidget->currentWidget(), w->zcashdtab);
        node->chain(5, { { "PQReady", 110 } });
        tick();
        QTRY_VERIFY(!hasTab());
        QCOMPARE(w->ui->tabWidget->indexOf(w->zcashdtab), 4);
    }

    // A wallet with YED shows it on a node that has no Vault height; another wallet or network does not
    void heldYedStaysVisible() {
        node->chain(160, { { "PQReady", 110 }, { "Vault", 150 } });
        node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = 1234;
        open();
        QTRY_COMPARE(QSettings().value("yellowback/held/regtest/aaaaaaaaaaaaaaaa/cents").toInt(), 1234);

        node->chain(160, { { "PQReady", 110 } });
        node->results["getwalletinfo"]["yed_held"] = true;
        node->results["getwalletinfo"]["yed_unlocked"] = true;
        tick();
        QTRY_VERIFY2(w->balYed->text().contains("12.34") && w->balYed->text().contains("read-only"), qPrintable(w->balYed->text()));
        QTRY_VERIFY(banner().contains("could spend one and burn the YED"));
        QVERIFY(hasTab());
        QVERIFY(hasRows());
        QVERIFY(banner().contains("shown read-only"));
        QVERIFY(!canSendYed());

        // The same after a start of the wallet
        close();
        node->methods.clear();
        open();
        QTRY_VERIFY(hasTab());
        QTRY_COMPARE(w->balYed->text(), QString("last seen $12.34 YED at height 160; read-only"));
        // and on the pages: the node has no answer, so no 0 stands there
        QCOMPARE(tabLabel("lblYedConfirmed"), w->balYed->text());
        QCOMPARE(tabLabel("lblAvailable"), w->balYed->text());
        for (const char* l : { "lblYedUnconfirmed", "lblSupply", "lblVaults", "lblUnbacked", "lblIndexHeight", "lblMintStatus" })
            QCOMPARE(tabLabel(l), QString("-"));
        QVERIFY2(banner().contains("$12.34 YED"), qPrintable(banner()));
        QCOMPARE(node->yedCalls(), 0);

        // The node is started again with another wallet while this one stays open
        node->chain(161, { { "PQReady", 110 } });
        node->results["getwalletinfo"] = { {"mnemonic_seedfp", std::string(64, 'c')}, {"yed_held", false} };
        tick();
        QTRY_VERIFY(!hasTab());

        // Another wallet from the start
        close();
        node->results["getwalletinfo"] = { {"mnemonic_seedfp", std::string(64, 'b')}, {"yed_held", false} };
        node->methods.clear();
        open();
        QTRY_VERIFY(node->methods.contains("getwalletinfo") && gate().state(FeatureGate::VAULT) == State::NotSet);
        QTest::qWait(100);
        QVERIFY(!hasTab());
        QVERIFY(!hasRows());
    }

    void holdVault(qint64 zat, const char* status = "ACTIVE") {
        using namespace YellowbackRpc;
        node->results[LISTPOSITIONS] = json::array({ { {Position::TXID, std::string(64, 'e')}, {Position::STATUS, status},
                                                       {Position::COLLATERAL_ZAT, zat}, {Position::LOCK_HEIGHT, 900} } });
    }
    void syncing(int estimated) {
        node->results["getblockchaininfo"]["verificationprogress"] = 0.5;
        if (estimated > 0) node->results["getblockchaininfo"]["estimatedheight"] = estimated;
    }

    // A node that builds its chain again, and one that has the upgrade but no Yellowback
    void heldFundsWhereTheNodeCannotAnswer() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 } };
        const QString yed = "last seen $12.34 YED at height 160", vaults = "last seen 7 YEC at height 160";
        auto hold = [&]() { node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = 1234; holdVault(700000000); };
        node->chain(160, heights);
        hold();
        open();
        QTRY_COMPARE(QSettings().value("yellowback/held/regtest/aaaaaaaaaaaaaaaa/height").toInt(), 160);
        QTRY_COMPARE(w->balYed->text(), QString("$12.34 YED"));
        QTRY_VERIFY(w->balVaultCollateral->text().startsWith("7 YEC in 1 active vault(s)"));
        close();

        // Below the upgrade: scheduled, as far as this node knows
        node->chain(100, heights);
        node->results["yed_getinfo"][YellowbackRpc::Info::HEIGHT] = -1;
        syncing(400);
        open();
        QTRY_COMPARE(w->balYed->text(), yed);
        QTRY_COMPARE(w->balVaultCollateral->text(), vaults);
        QTRY_COMPARE(tabLabel("lblYedConfirmed"), yed);
        QTRY_VERIFY2(tabLabel("lblVaultAction").contains(vaults), qPrintable(tabLabel("lblVaultAction")));
        QVERIFY(hasRows());

        // Past the upgrade, but not yet at the blocks with the coins: the node answers 0
        node->chain(155, heights);
        syncing(400);
        QSignalSpy balance(&yb(), &YellowbackController::balanceUpdated), positions(&yb(), &YellowbackController::positionsUpdated);
        tick();
        QTRY_VERIFY(yb().isAvailable() && gate().tipHeight() == 155 && balance.count() > 0 && positions.count() > 0);
        QCOMPARE(w->balYed->text(), yed);
        QCOMPARE(w->balVaultCollateral->text(), vaults);
        QCOMPARE(tabLabel("lblYedConfirmed"), yed);
        QCOMPARE(QSettings().value("yellowback/held/regtest/aaaaaaaaaaaaaaaa/cents").toInt(), 1234);

        node->chain(400, heights);
        hold();
        tick();
        QTRY_COMPARE(w->balYed->text(), QString("$12.34 YED"));
        QTRY_VERIFY(w->balVaultCollateral->text().startsWith("7 YEC in 1 active vault(s)"));     // by a reply of its own
        QTRY_COMPARE(yedRecord("height"), QString("400"));

        // Vault is active, Yellowback is not available
        node->chain(401, heights);
        node->results.remove("yed_getinfo");
        tick();
        QTRY_COMPARE(w->balYed->text(), QString("last seen $12.34 YED at height 400"));
        QTRY_COMPARE(w->balVaultCollateral->text(), QString("last seen 7 YEC at height 400"));
    }

    // YEC in a vault that is void is still the wallet's
    void heldVoidVault() {
        node->chain(160, { { "PQReady", 110 }, { "Vault", 150 } });
        holdVault(700000000, "VOID");
        open();
        QTRY_VERIFY(QSettings().contains("yellowback/held/regtest/aaaaaaaaaaaaaaaa/collateral"));
        node->chain(161, { { "PQReady", 110 } });
        tick();
        QTRY_COMPARE(w->balVaultCollateral->text(), QString("last seen 7 YEC at height 160; read-only"));
        QTest::qWait(100);
        QVERIFY(hasTab());
    }

    // The Yugen balance is recorded too: many nodes do not report it at all
    void heldYugenStaysVisible() {
        const json none = node->results["z_gettotalbalance"];
        const QString seen = "+ Yugen last seen 5.1 YEC at height 220";
        auto yugen = [&](const char* amount) { node->results["z_gettotalbalance"]["yugen"] = amount; };
        node->chain(220, { { "PQReady", 110 }, { "Yugen", 208 } });
        node->yugen("0.00");
        yugen("5.00");
        node->results["z_gettotalbalance"]["yugen_pending"] = "0.10";
        open();
        QTRY_VERIFY(shielded().contains("+ Yugen 5 YEC"));
        QTRY_VERIFY(QSettings().contains("yugen/held/regtest/aaaaaaaaaaaaaaaa/height"));

        // a node without the height, with it, and one that has not come to it: none reports the account
        node->results["z_gettotalbalance"] = none;
        int tip = 221;
        for (const QMap<QString, int>& heights : { QMap<QString, int>{}, { { "Yugen", 208 } }, { { "Yugen", 500 } } }) {
            node->chain(tip++, heights);
            tick();
            QTRY_VERIFY2(shielded().contains(seen), qPrintable(shielded()));
            QTRY_COMPARE(gate().height(FeatureGate::YUGEN), heights.value("Yugen", -1));
            QTRY_VERIFY2(shielded().contains(seen), qPrintable(shielded()));
            QCOMPARE(total(), QString("3.5 YEC (without Yugen)"));
            QVERIFY(w->ui->balSheilded->toolTip().contains("reports no Yugen account"));
        }

        // after a start, on a node whose account has an error, and on one that builds its chain again
        close();
        node->chain(224, { { "Yugen", 208 } });
        yugen("0.00");
        node->results["z_gettotalbalance"]["yugen_error"] = "boom";
        open();
        QTRY_VERIFY2(shielded().contains(seen), qPrintable(shielded()));
        QVERIFY(w->ui->balSheilded->toolTip().contains("boom"));
        node->results["z_gettotalbalance"].erase("yugen_error");
        node->chain(210, { { "Yugen", 208 } });
        syncing(0);
        tick();
        QTRY_VERIFY(w->ui->balSheilded->toolTip().contains("still syncing"));
        QVERIFY2(shielded().contains(seen), qPrintable(shielded()));

        // another wallet has its own
        node->chain(225, { { "Yugen", 208 } });
        node->results["z_gettotalbalance"] = none;
        node->results["getwalletinfo"]["mnemonic_seedfp"] = std::string(64, 'c');
        tick();
        QTRY_VERIFY2(shielded().contains("+ Yugen unknown"), qPrintable(shielded()));
        QCOMPARE(total(), QString("3.5 YEC (without Yugen)"));
        QCOMPARE(QSettings().value("yugen/held/regtest/aaaaaaaaaaaaaaaa/amount").toString(), QString("5.10000000"));
        QVERIFY(!QSettings().contains("yugen/held/regtest/cccccccccccccccc/amount"));
    }

    // The node has another wallet while this one stays open, and is slow to name it
    void nothingIsSavedForAWalletNotYetNamed_data() {
        QTest::addColumn<QString>("record");
        QTest::addColumn<double>("first");
        QTest::addColumn<double>("second");
        QTest::newRow("YED")   << "yellowback/held/regtest/%1/cents" << 1234.0 << 99.0;
        QTest::newRow("Yugen") << "yugen/held/regtest/%1/amount"     << 5.0    << 1.0;
    }
    void nothingIsSavedForAWalletNotYetNamed() {
        QFETCH(QString, record);
        QFETCH(double, first);
        QFETCH(double, second);
        auto recorded = [&](char wallet) { return QSettings().value(record.arg(QString(16, wallet)), -1).toDouble(); };
        auto answer = [&](int tip, int cents, const char* yugen) {
            node->chain(tip, { { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 160 } });
            node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = cents;
            node->yugen(yugen);
        };
        answer(170, 1234, "5.00");
        open();
        QTRY_COMPARE(recorded('a'), first);

        const json info = node->results.take("getwalletinfo");
        answer(171, 99, "1.00");
        tick();
        QTRY_VERIFY2(shielded().contains("the node reports 1 YEC; last seen 5 YEC"), qPrintable(shielded()));
        QTRY_COMPARE(yb().confirmedCents(), 99);
        QTest::qWait(100);
        QCOMPARE(recorded('a'), first);

        node->results["getwalletinfo"] = info;
        node->results["getwalletinfo"]["mnemonic_seedfp"] = std::string(64, 'b');
        answer(172, 99, "1.00");
        tick();
        QTRY_COMPARE(recorded('b'), second);
        QCOMPARE(recorded('a'), first);
    }

    // The chain is complete, but the wallet still looks for its coins in it
    void walletBeingRestored() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 155 } };
        const QString yedKey = "yellowback/held/regtest/aaaaaaaaaaaaaaaa/cents", yugenKey = "yugen/held/regtest/aaaaaaaaaaaaaaaa/amount";
        node->chain(160, heights);
        node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = 1234;
        node->yugen("5.00");
        open();
        QTRY_COMPARE(QSettings().value(yedKey).toInt(), 1234);
        QTRY_COMPARE(QSettings().value(yugenKey).toDouble(), 5.0);

        node->results["getwalletinfo"]["restore_in_progress"] = true;
        node->yugen("0.00");
        node->chain(161, heights);
        tick();
        QTRY_COMPARE(yb().confirmedCents(), 0);
        QTest::qWait(100);
        QCOMPARE(QSettings().value(yedKey).toInt(), 1234);
        QCOMPARE(QSettings().value(yugenKey).toDouble(), 5.0);
        QCOMPARE(w->balYed->text(), QString("last seen $12.34 YED at height 160"));
        QVERIFY2(shielded().contains("+ Yugen last seen 5 YEC at height 160"), qPrintable(shielded()));

        // with nothing on record
        node->results["getwalletinfo"]["mnemonic_seedfp"] = std::string(64, 'b');
        node->chain(162, heights);
        tick();
        QTRY_COMPARE(w->balYed->text(), QString("unknown (the wallet is still being restored)"));
        QTRY_VERIFY2(shielded().endsWith("+ Yugen unknown"), qPrintable(shielded()));

        node->results["getwalletinfo"]["restore_in_progress"] = false;
        node->chain(163, heights);
        tick();
        QTRY_COMPARE(w->balYed->text(), QString("$0.00 YED"));
        QTRY_VERIFY2(shielded().endsWith("+ Yugen 0 YEC"), qPrintable(shielded()));
    }

    // A two-step action is followed until its transaction comes, also when the node is away meanwhile
    void actionFollowedWhileTheNodeIsAway() {
        node->chain(160, { { "PQReady", 110 }, { "Vault", 150 } });
        node->results["yed_listtransactions"] = json::array();
        open();
        QTRY_VERIFY(yb().isAvailable());
        QTest::qWait(100);
        QString error;
        int done = 0;
        yb().setPendingPollMs(20);
        yb().awaitPending("mint", QString(64, 'd'), 155, [&](const json&) { done++; }, [&](const QString& e) { error = e; });

        const quint16 port = node->server.serverPort();
        node->server.close();                                                   // refused connections
        QTest::qWait(200);
        QCOMPARE(error, QString());
        w->getRPC()->noConnection();                                            // and what a failed getinfo does
        QTest::qWait(200);
        QCOMPARE(error, QString());

        QVERIFY(node->server.listen(QHostAddress::LocalHost, port));
        node->results["yed_listtransactions"] = json::array({ { {"txid", std::string(64, 'e')}, {"type", "mint"}, {"height", 158} } });
        tick();
        QTRY_COMPARE(done, 1);
        QCOMPARE(error, QString());
    }

    // The node's reply is a 0 without an error where it has no Yugen account to look in: after a restore from
    // the phrase, until the wallet has a Yugen address again
    void yugenAfterARestoreFromThePhrase() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Yugen", 208 } };
        node->chain(220, heights);
        node->yugen("5.00");
        open();
        QTRY_COMPARE(yugenRecord("amount"), QString("5.00000000"));
        QCOMPARE(total(), QString("8.5 YEC"));

        node->yugen("0.00", false);
        block(221, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen last seen 5 YEC at height 220"));
        QVERIFY2(shieldedTip().contains("no Yugen address of this wallet yet"), qPrintable(shieldedTip()));
        QCOMPARE(total(), QString("3.5 YEC (without Yugen)"));
        QCOMPARE(yugenRecord("amount"), QString("5.00000000"));
        QCOMPARE(yugenRecord("height"), QString("220"));

        // The node does not list its addresses: what the 0 means is not known
        node->results.remove("z_listaddresses");
        QTimer closer;                                                          // of the error's dialog
        connect(&closer, &QTimer::timeout, []() { if (auto d = QApplication::activeModalWidget()) d->close(); });
        closer.start(20);
        block(222, heights);
        closer.stop();
        QCOMPARE(shielded(), QString("2 YEC  + Yugen last seen 5 YEC at height 220"));
        QCOMPARE(yugenRecord("height"), QString("220"));

        // The address is made again, and the account with it; then everything is spent
        node->yugen("5.00");
        block(223, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 5 YEC"));
        QCOMPARE(yugenRecord("height"), QString("223"));
        node->yugen("0.00");
        node->results["listtransactions"] = json::array({ yugenSend(4.99, 224) });
        block(224, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 0 YEC"));
        QCOMPARE(total(), QString("3.5 YEC"));
        QCOMPARE(yugenRecord("amount"), QString("0.00000000"));
    }

    static json yugenSend(double amount, int height) {
        return { {"pool", "yugen"}, {"address", "yqrf1x"}, {"category", "send"}, {"amount", -amount}, {"fee", -0.01},
                 {"txid", std::string(64, 'd')}, {"confirmations", 1}, {"blockheight", height} };
    }

    // The node's Yugen engine is still scanning: what it has found so far does not replace the record
    void lowerYugenThanTheRecord() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Yugen", 208 } };
        const QString both = "2 YEC  + Yugen: the node reports %1 YEC; last seen 5 YEC at height 220";
        node->chain(220, heights);
        node->yugen("5.00");
        open();
        QTRY_COMPARE(yugenRecord("height"), QString("220"));

        node->yugen("0.00");
        block(221, heights);
        QCOMPARE(shielded(), both.arg(0));
        QCOMPARE(total(), QString("3.5 YEC (Yugen as the node reports it)"));
        QCOMPARE(yugenRecord("amount"), QString("5.00000000"));
        node->yugen("2.00");
        // Sends of before the record, one of no given height, and one that is too small explain nothing
        for (const json& send : { yugenSend(3, 219), yugenSend(3, 0), yugenSend(2.5, 222) }) {
            node->results["listtransactions"] = json::array({ send });
            block(gate().tipHeight() + 1, heights);
            QCOMPARE(shielded(), both.arg(2));
            QCOMPARE(total(), QString("5.5 YEC (Yugen as the node reports it)"));
            QCOMPARE(yugenRecord("amount"), QString("5.00000000"));
        }
        // found again
        node->results["listtransactions"] = json::array();
        node->yugen("5.00");
        block(230, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 5 YEC"));
        QCOMPARE(yugenRecord("height"), QString("230"));
        // a send that explains it
        node->yugen("2.00");
        node->results["listtransactions"] = json::array({ yugenSend(2.99, 231) });
        block(231, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 2 YEC"));
        QCOMPARE(total(), QString("5.5 YEC"));
        QCOMPARE(yugenRecord("amount"), QString("2.00000000"));
        QCOMPARE(yugenRecord("height"), QString("231"));
    }

    // A lower amount without a send is taken in the end: at 100 heights, not at 100 refreshes
    void lowerYugenIsTakenInTheEnd() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Yugen", 208 } };
        node->chain(220, heights);
        node->yugen("5.00");
        open();
        QTRY_COMPARE(yugenRecord("height"), QString("220"));
        auto next = [&](int tip) {
            node->chain(tip, heights);
            tick();
            QTRY_COMPARE(yugenRecord("lowerheight"), QString::number(tip));
        };
        node->yugen("0.00");
        for (int tip = 221; tip < 230; tip++) next(tip);
        w->getRPC()->refresh(true);
        QTest::qWait(100);
        QCOMPARE(yugenRecord("lowerblocks"), QString("9"));
        node->yugen("1.00");                                                    // another amount: from the start
        next(230);
        QCOMPARE(yugenRecord("lowerblocks"), QString("1"));
        close();                                                                // counted over a restart
        open();
        for (int tip = 231; tip < 329; tip++) next(tip);
        QCOMPARE(yugenRecord("lowerblocks"), QString("99"));
        QCOMPARE(yugenRecord("amount"), QString("5.00000000"));
        block(329, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 1 YEC"));
        QCOMPARE(yugenRecord("amount"), QString("1.00000000"));
        QVERIFY(yugenRecord("lower").isEmpty());
    }

    // The same reply for the wallet that never used Yugen: no 0, no alarm, nothing on record
    void yugenNeverUsed() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Yugen", 208 } };
        node->chain(220, heights);
        node->yugen("0.00", false);
        open();
        QTRY_COMPARE(shielded(), QString("2 YEC  + Yugen (no address yet)"));
        QTest::qWait(100);
        QCOMPARE(total(), QString("3.5 YEC"));
        QVERIFY2(shieldedTip().contains("restored from its phrase") && !shieldedTip().contains("unknown"), qPrintable(shieldedTip()));
        QVERIFY(yugenRecord("height").isEmpty());

        node->yugen("0.00");                                                    // the first address
        block(221, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 0 YEC"));
        QCOMPARE(yugenRecord("height"), QString("221"));
    }

    // 99.99% of a long chain leaves many blocks out
    void nodeBehindItsHeaders_data() {
        QTest::addColumn<json>("headers");
        QTest::newRow("100 blocks behind") << json(400);
        QTest::newRow("no headers given")  << json(nullptr);
    }
    void nodeBehindItsHeaders() {
        QFETCH(json, headers);
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 155 } };
        auto behind = [&](int tip) {
            node->chain(tip, heights);
            node->results["getblockchaininfo"]["verificationprogress"] = 0.99995;
            if (headers.is_null()) node->results["getblockchaininfo"].erase("headers");
            else                   node->results["getblockchaininfo"]["headers"] = headers;
        };
        behind(300);
        node->yugen("0.00");
        open();
        QTRY_COMPARE(gate().tipHeight(), 300);
        QTest::qWait(100);
        QCOMPARE(w->balYed->text(), QString("unknown (the node is still syncing)"));
        QCOMPARE(w->balVaultCollateral->text(), QString("unknown (the node is still syncing)"));
        QCOMPARE(shielded(), QString("2 YEC  + Yugen unknown"));
        QCOMPARE(total(), QString("3.5 YEC (without Yugen)"));
        QVERIFY(w->ui->lblSyncWarning->isVisible());
        QVERIFY(yedRecord("height").isEmpty());
        QVERIFY(yugenRecord("height").isEmpty());

        // with a record
        node->chain(400, heights);
        node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = 1234;
        node->yugen("5.00");
        tick();
        QTRY_COMPARE(yedRecord("cents"), QString("1234"));
        QTRY_COMPARE(yugenRecord("height"), QString("400"));
        behind(300);
        node->yugen("0.00");
        tick();
        QTRY_COMPARE(gate().tipHeight(), 300);
        QTest::qWait(100);
        QCOMPARE(w->balYed->text(), QString("last seen $12.34 YED at height 400"));
        QCOMPARE(shielded(), QString("2 YEC  + Yugen last seen 5 YEC at height 400"));
        QCOMPARE(yedRecord("cents"), QString("1234"));
        QCOMPARE(yugenRecord("amount"), QString("5.00000000"));
    }

    // One block behind the newest header is shown as usual, but not recorded
    void oneBlockBehind() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 155 } };
        node->chain(160, heights);
        node->results["getblockchaininfo"]["headers"] = 161;
        node->yugen("0.00");
        open();
        QTRY_COMPARE(w->balYed->text(), QString("$0.00 YED"));
        QTRY_COMPARE(shielded(), QString("2 YEC  + Yugen 0 YEC"));
        QTest::qWait(100);
        QVERIFY(yedRecord("height").isEmpty());
        QVERIFY(yugenRecord("height").isEmpty());
    }

    // A node that has part of the Yugen notes again: the record is shown, and that part is not in the total
    void totalWithoutAPartOfYugen() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Yugen", 155 } };
        node->chain(160, heights);
        node->yugen("5.00");
        open();
        QTRY_COMPARE(yugenRecord("height"), QString("160"));
        node->chain(157, heights);
        syncing(200);
        node->yugen("2.00");
        tick();
        QTRY_COMPARE(shielded(), QString("2 YEC  + Yugen last seen 5 YEC at height 160"));
        QCOMPARE(total(), QString("3.5 YEC (without Yugen)"));
    }

    // The node gives no time for a payment that only its Yugen account knows, and refuses to list the payments
    // of a Yugen address while that account cannot answer
    void yugenPaymentsAreListed() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Yugen", 155 } };
        const std::string addr = "yqrf1" + std::string(60, 'q');
        const json row = { {"pool", "yugen"}, {"address", addr}, {"category", "receive"}, {"amount", 5.0}, {"txid", std::string(64, 'e')}, {"confirmations", 3} };
        json note = row;
        note["change"] = false;
        note["memo"]   = "f600";
        node->chain(160, heights);
        node->yugen("5.00");
        node->results["listtransactions"]        = json::array({ row });
        node->results["z_listreceivedbyaddress"] = json::array({ note });
        node->results["gettransaction"]          = { {"txid", std::string(64, 'e')}, {"pool", "yugen"}, {"confirmations", 3} };
        open();
        const auto* model = w->getRPC()->getTransactionsModel();
        QTRY_COMPARE(model->rowCount(QModelIndex()), 1);
        QCOMPARE(model->data(model->index(0, 2), Qt::DisplayRole).toString(), QString("date not given by the node"));
        QCOMPARE(model->data(model->index(0, 4), Qt::DisplayRole).toString(), QString("5 YEC"));

        // by its confirmations it is between the two that have a time
        auto dated = [](const char* id, int confirmations, qint64 time) {
            return json{ {"category", "receive"}, {"address", "s1x"}, {"amount", 1.0}, {"txid", id}, {"confirmations", confirmations}, {"time", time} };
        };
        node->results["listtransactions"] = json::array({ dated("old", 900000, 1590000000), dated("new", 1, 1797000000), row,
                                                          json{ {"category", 5}, {"txid", nullptr} } });
        json odd = note;                                                        // fields that are missing or of another type
        odd.erase("change"); odd["memo"] = nullptr; odd["amount"] = "x";
        node->results["z_listreceivedbyaddress"] = json::array({ note, odd });
        block(161, heights);
        QCOMPARE(model->rowCount(QModelIndex()), 3);
        QCOMPARE(model->getTxId(0), QString("new"));
        QCOMPARE(model->getTxId(1), QString(64, 'e'));
        QCOMPARE(model->getTxId(2), QString("old"));

        node->results.remove("z_listreceivedbyaddress");
        block(162, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 5 YEC"));
    }

    // A wallet with two Yugen addresses: the node lists every note for each of them, under the first one
    void yugenPaymentsOfTwoAddresses_data() {
        QTest::addColumn<QString>("owner");         // in the rows; "": no such field
        QTest::addColumn<QStringList>("shown");
        const QString first = "yqrf1" + QString(60, 'q'), second = "yqrf1" + QString(60, 'p');
        QTest::newRow("first")     << first             << QStringList{ first, first };
        QTest::newRow("second")    << second            << QStringList{ second, second };
        QTest::newRow("not asked") << QString("yqrf1x") << QStringList{ second, second };
        QTest::newRow("no field")  << QString()         << QStringList{ second, second };
    }
    void yugenPaymentsOfTwoAddresses() {
        QFETCH(QString, owner);
        QFETCH(QStringList, shown);
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Yugen", 155 } };
        json rows = json::array();
        for (int pos : { 7, 8 }) {                  // two equal payments in one transaction
            json row = { {"pool", "yugen"}, {"amount", 5.0}, {"txid", std::string(64, 'e')}, {"outindex", pos}, {"confirmations", 3}, {"change", false}, {"memo", "f6"} };
            if (!owner.isEmpty()) row["address"] = owner.toStdString();
            rows.push_back(row);
        }
        node->chain(160, heights);
        node->yugen("10.00");
        node->results["z_listaddresses"]         = json::array({ "yqrf1" + std::string(60, 'q'), "yqrf1" + std::string(60, 'p') });
        node->results["z_listreceivedbyaddress"] = rows;
        node->results["gettransaction"]          = { {"txid", std::string(64, 'e')}, {"pool", "yugen"}, {"confirmations", 3} };
        open();
        const auto* model = w->getRPC()->getTransactionsModel();
        QTRY_VERIFY(model->rowCount(QModelIndex()) > 0);
        QStringList addresses;
        for (int i = 0; i < model->rowCount(QModelIndex()); i++) addresses << model->getAddr(i);
        QCOMPARE(addresses, shown);
        QCOMPARE(w->getRPC()->getModel()->getUsedAddresses().size(), 2);        // neither is called unused
    }

    // The wallet refreshes three times a minute; the settings file is written when a record changes
    void recordsAreWrittenOnChangeOnly() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 155 } };
        const QDateTime old = QDateTime::currentDateTime().addDays(-1);
        auto age = [&]() {
            QSettings().sync();
            QFile f(QSettings().fileName());
            QVERIFY(f.open(QIODevice::ReadWrite) && f.setFileTime(old, QFileDevice::FileModificationTime));
        };
        auto written = [&]() { QSettings().sync(); return QFileInfo(QSettings().fileName()).lastModified() > old.addSecs(60); };
        node->chain(160, heights);
        node->yugen("5.00");
        open();
        QTRY_COMPARE(yugenRecord("height"), QString("160"));
        QTRY_COMPARE(yedRecord("height"), QString("160"));
        QTest::qWait(100);
        age();
        for (int i = 0; i < 3; i++) {
            w->getRPC()->refresh(i == 2);       // the last one reads the balances again too
            QTest::qWait(100);
        }
        QVERIFY(!written());
        node->yugen("6.00");
        block(161, heights);
        QCOMPARE(yugenRecord("amount"), QString("6.00000000"));
        QCOMPARE(yedRecord("height"), QString("161"));
        QVERIFY(written());
    }

    // An earlier call reads the new block before the refresh that finds it: it is recorded all the same
    void blockReadBeforeItsRefresh() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 } };
        node->chain(160, heights);
        open();
        QTRY_COMPARE(yedRecord("height"), QString("160"));
        node->chain(161, heights);
        node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = 1234;
        QSignalSpy positions(&yb(), &YellowbackController::positionsUpdated);
        yb().refresh();
        QTRY_VERIFY(yb().confirmedCents() == 1234 && positions.count() > 0);
        QCOMPARE(yedRecord("height"), QString("160"));                          // the chain is not read yet
        tick();
        QTRY_COMPARE(yedRecord("height"), QString("161"));
        QCOMPARE(yedRecord("cents"), QString("1234"));
    }

    // The reply to an earlier refresh comes after the newer one
    void lateReplyOfAnEarlierRefresh() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 155 } };
        auto late = [&](const char* method, const std::function<void()>& change) {
            const int before = gate().tipHeight();
            node->holdMethod = method;
            block(before + 1, heights);
            QCOMPARE(node->held.size(), 1);
            node->holdMethod.clear();
            change();
            block(before + 2, heights);
            node->held.takeFirst()();
            QTest::qWait(100);
        };
        node->chain(160, heights);
        node->yugen("5.00");
        node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = 1234;
        open();
        QTRY_COMPARE(yugenRecord("height"), QString("160"));
        QTRY_COMPARE(yedRecord("height"), QString("160"));

        late("z_gettotalbalance", [&]() { node->yugen("7.00"); });
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 7 YEC"));
        QCOMPARE(total(), QString("10.5 YEC"));
        QCOMPARE(yugenRecord("amount"), QString("7.00000000"));
        QCOMPARE(yugenRecord("height"), QString("162"));

        late("yed_getbalance", [&]() { node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = 99; });
        QCOMPARE(w->balYed->text(), QString("$0.99 YED"));
        QCOMPARE(yedRecord("cents"), QString("99"));
        late("yed_listpositions", [&]() { holdVault(700000000); });
        QVERIFY2(w->balVaultCollateral->text().startsWith("7 YEC in 1 active"), qPrintable(w->balVaultCollateral->text()));
        QCOMPARE(yedRecord("collateral"), QString("700000000"));
    }

    // The node answers for a locked wallet with the Yugen account of the last unlock
    void lockedWallet() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Yugen", 155 } };
        json& info = node->results["getwalletinfo"];
        node->chain(160, heights);
        node->yugen("0.00");
        info["unlocked_until"] = 0;
        open();
        QTRY_COMPARE(shielded(), QString("2 YEC  + Yugen unknown"));            // nothing on record
        QTRY_VERIFY2(shieldedTip().contains("wallet is locked"), qPrintable(shieldedTip()));

        info["unlocked_until"] = 1900000000;
        node->yugen("5.00");
        block(161, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 5 YEC"));
        QCOMPARE(yugenRecord("height"), QString("161"));

        info["unlocked_until"] = 0;
        block(162, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 5 YEC as of the last unlock"));
        QCOMPARE(total(), QString("8.5 YEC (Yugen as of the last unlock)"));
        QCOMPARE(yugenRecord("height"), QString("161"));
        node->yugen("0.00");
        block(163, heights);
        QCOMPARE(shielded(), QString("2 YEC  + Yugen last seen 5 YEC at height 161"));
        QCOMPARE(yugenRecord("amount"), QString("5.00000000"));

        // Unlocked after the balance was read: read again, before anything is recorded
        node->holdMethod = "getwalletinfo";
        block(164, heights);
        node->holdMethod.clear();
        node->held.clear();
        info["unlocked_until"] = 1900000000;
        node->yugen("6.00");
        w->getRPC()->getYellowback()->refresh();
        QTRY_COMPARE(yugenRecord("amount"), QString("6.00000000"));
        QCOMPARE(shielded(), QString("2 YEC  + Yugen 6 YEC"));
    }

    // One failed yed_getinfo is not the last word
    void yellowbackIsAskedAgain() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 } };
        auto asked = [&]() { return node->methods.count("yed_getinfo"); };
        node->chain(140, heights);
        const json good = node->results.take("yed_getinfo");
        open();
        QTRY_COMPARE(gate().state(FeatureGate::VAULT), State::Scheduled);
        QTRY_COMPARE(asked(), 1);
        // at every block, but not more than once a minute
        for (int tip = 141; tip < 145; tip++) {
            node->chain(tip, heights);
            node->results.remove("yed_getinfo");
            tick();
            QTRY_COMPARE(gate().tipHeight(), tip);
        }
        QCOMPARE(asked(), 1);
        QVERIFY(!yb().isAvailable());

        // the upgrade becomes active: asked at once
        node->chain(150, heights);
        tick();
        QTRY_VERIFY(yb().isAvailable());
        QVERIFY(canSendYed());

        // and after a minute with no change of the upgrade
        close();
        node->chain(160, heights);
        node->results.remove("yed_getinfo");
        open();
        QTRY_VERIFY2(banner().contains("has no Yellowback RPCs"), qPrintable(banner()));
        yb().setProbeIntervalMs(0);
        node->chain(161, heights);
        tick();
        QTRY_VERIFY(yb().isAvailable());
        QVERIFY(canSendYed());
    }

    // The node was away: what it says of its chain and wallet before does not count any more
    void connectionLostAndBack() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 } };
        node->chain(160, heights);
        node->results["yed_getbalance"][YellowbackRpc::Balance::CONFIRMED_CENTS] = 1234;
        open();
        QTRY_VERIFY(QSettings().contains("yellowback/held/regtest/aaaaaaaaaaaaaaaa/cents"));
        w->getRPC()->noConnection();
        QCOMPARE(gate().state(FeatureGate::VAULT), State::Unknown);
        QCOMPARE(w->balYed->text(), QString("last seen $12.34 YED at height 160"));
        QVERIFY(hasTab());
        QVERIFY(!canSendYed());
        tick();                                                                 // the same height
        QTRY_COMPARE(w->balYed->text(), QString("$12.34 YED"));
        QTRY_VERIFY(canSendYed());
        QTRY_VERIFY(!shielded().isEmpty());
    }

    // While the node syncs, the blocks left are counted from the network's height
    void countdownWhileSyncing() {
        const QMap<QString, int> heights{ { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 500 } };
        node->chain(100, heights);
        syncing(400);
        open();
        QTRY_VERIFY2(banner().contains("height 150 (the network has probably passed it; this node is still syncing, at height 100)"), qPrintable(banner()));
        QTRY_VERIFY(w->ui->balSheilded->toolTip().contains("height 500 (about 100 blocks"));
        // the node answers 0, but the coins may come with a later block
        QTRY_VERIFY(yb().isAvailable());
        QTest::qWait(100);
        for (const QString& t : { w->balYed->text(), w->balVaultCollateral->text(), tabLabel("lblYedConfirmed") })
            QCOMPARE(t, QString("unknown (the node is still syncing)"));
        QVERIFY2(shielded().endsWith("+ Yugen (from height 500)"), qPrintable(shielded()));      // the network is at 400
        node->chain(101, heights);
        syncing(0);
        tick();
        QTRY_VERIFY2(banner().contains("height 150 (this node is still syncing, at height 101)"), qPrintable(banner()));
        QTRY_VERIFY2(shielded().endsWith("+ Yugen unknown (from height 500)"), qPrintable(shielded()));

        // past both, and the account is reported empty
        node->chain(520, heights);
        syncing(900);
        node->yugen("0.00");
        tick();
        QTRY_VERIFY2(shielded().endsWith("+ Yugen unknown"), qPrintable(shielded()));
        QTRY_COMPARE(w->balYed->text(), QString("unknown (the node is still syncing)"));
        node->results["getblockchaininfo"]["verificationprogress"] = 1.0;
        tick();
        QTRY_VERIFY2(shielded().endsWith("+ Yugen 0 YEC"), qPrintable(shielded()));
        QTRY_COMPARE(w->balYed->text(), QString("$0.00 YED"));
    }

    // The node says that the wallet held YED, and nothing is recorded here
    void heldYedOfUnknownAmount() {
        node->chain(5, { { "PQReady", 110 } });
        node->results["getwalletinfo"]["yed_held"] = true;
        open();
        QTRY_VERIFY(hasTab());
        QVERIFY(w->balYed->text().contains("unknown (this wallet has held YED)"));
        QCOMPARE(w->balVaultCollateral->text(), w->balYed->text());
        QTRY_VERIFY2(banner().contains("This wallet has held YED") && !banner().contains("holds YED"), qPrintable(banner()));
    }

    void showUpcoming() {
        QVERIFY(!Settings::getInstance()->getShowUpcoming());
        Settings::getInstance()->setShowUpcoming(true);
        node->chain(5, { { "PQReady", 110 } });
        open();
        QTRY_VERIFY(gate().state(FeatureGate::VAULT) == State::NotSet);
        QTRY_VERIFY(hasTab());
        QTRY_VERIFY(shielded().contains("not scheduled on this network"));
        QVERIFY(banner().contains("not scheduled on this network"));
        QVERIFY(!canSendYed());
        QCOMPARE(node->yedCalls(), 0);
        Settings::getInstance()->setShowUpcoming(false);
        yb().upcomingChanged();
        w->getRPC()->showShieldedBalance();
        QVERIFY(!hasTab());
        QVERIFY(!shielded().contains("Yugen"));
    }

    // Vault is set, but this node has no Yellowback: the tab says so
    void vaultWithoutYellowback() {
        node->chain(160, { { "PQReady", 110 }, { "Vault", 150 } });
        node->results.remove("yed_getinfo");
        open();
        QTRY_VERIFY(hasTab());
        QTRY_VERIFY2(banner().contains("has no Yellowback RPCs"), qPrintable(banner()));
        QVERIFY(!canSendYed());
    }

    void yugenText_data() {
        QTest::addColumn<int>("height");        // of Yugen; 0: none. The tip is 100.
        QTest::addColumn<QString>("fields");
        QTest::addColumn<bool>("upcoming");
        QTest::addColumn<QString>("text");      // "": no Yugen text
        QTest::addColumn<QString>("tip");
        QTest::newRow("not set, helpers")   << 0   << R"({"yugen":"0.00","yugen_pending":"0.00"})" << false << "" << "";
        QTest::newRow("not set, held")      << 0   << R"({"yugen":"1.00"})"         << false << "not scheduled" << "read-only";
        QTest::newRow("not set, incoming")  << 0   << R"({"yugen":"0.00","yugen_pending":"0.10"})" << false << "+ Yugen" << "read-only";
        QTest::newRow("not set, outgoing")  << 0   << R"({"yugen":"0.00","yugen_outgoing_pending":"0.10"})" << false << "outgoing pending" << "read-only";
        QTest::newRow("not set, error")     << 0   << R"({"yugen":"0.00","yugen_error":"boom"})" << false << "+ Yugen" << "Yugen account: boom";
        QTest::newRow("not set, upcoming")  << 0   << "{}"                            << true  << "not scheduled" << "";
        QTest::newRow("scheduled")          << 208 << "{}"                            << false << "(from height 208)" << "starts at height 208 (about 108 blocks";
        QTest::newRow("active")             << 96  << R"({"yugen":"0.00"})"         << false << "+ Yugen" << "Yugen incoming";
        QTest::newRow("active, no account") << 96  << "{}"                            << false << "+ Yugen unknown" << "reports no Yugen account";
        QTest::newRow("active, error")      << 96  << R"({"yugen":"0.00","yugen_error":"boom"})" << false << "+ Yugen unknown" << "Yugen account: boom";
    }
    void yugenText() {
        QFETCH(int, height);
        QFETCH(QString, fields);
        QFETCH(bool, upcoming);
        QFETCH(QString, text);
        QFETCH(QString, tip);
        node->chain(100, height == 0 ? QMap<QString, int>() : QMap<QString, int>{ { "Yugen", height } });
        FeatureGate g;
        QVERIFY(g.applyBlockchainInfo(node->results["getblockchaininfo"]));
        json reply = json::parse(fields.toStdString());
        reply["private"] = "2.00";
        const auto t = Controller::shieldedText(reply, g, upcoming, std::nullopt, { true, false, false });
        QVERIFY(t.text.startsWith(Settings::getZECDisplayFormat(2.0)));
        QVERIFY2(text.isEmpty() ? !t.text.contains("Yugen") : t.text.contains(text), qPrintable(t.text));
        QVERIFY2(t.tip.contains(tip), qPrintable(t.tip));
    }

    void addressBook() {
        FeatureGate g;
        const QString yugen = "yqrf1" + B32, yed = "yrf" + B58;
        QCOMPARE(AddressBook::refusal(g, yugen), QString());                    // offline: a label may be saved
        node->chain(5, { { "PQReady", 110 } });
        g.applyBlockchainInfo(node->results["getblockchaininfo"]);
        QCOMPARE(AddressBook::refusal(g, "rqf" + B58), QString());              // scheduled
        QVERIFY(AddressBook::refusal(g, yugen).contains("Yugen is not active"));
        QVERIFY(AddressBook::refusal(g, yed).contains("Yellowback is not active"));
        QVERIFY(AddressBook::refusal(g, "tqf" + B58).contains("another network"));
        QCOMPARE(AddressBook::refusal(g, "s1" + QString(33, '3')), QString());
        node->chain(5, { { "PQReady", 110 }, { "Vault", 150 }, { "Yugen", 208 } });
        g.applyBlockchainInfo(node->results["getblockchaininfo"]);
        QCOMPARE(AddressBook::refusal(g, yugen), QString());
        QCOMPARE(AddressBook::refusal(g, yed), QString());
        QVERIFY(AddressBook::isBookAddress(yed));
    }

    void realNode() {
        const QString conf = qEnvironmentVariable("HIDEINACTIVE_CONF"), expect = qEnvironmentVariable("HIDEINACTIVE_EXPECT");
        if (conf.isEmpty()) QSKIP("set HIDEINACTIVE_CONF and HIDEINACTIVE_EXPECT to run this against a node");
        QFile f(conf);
        QVERIFY(f.open(QIODevice::ReadOnly));
        writeConf(f.readAll());
        w = std::make_unique<MainWindow>();
        w->show();
        QTRY_VERIFY_WITH_TIMEOUT(gate().state(FeatureGate::VAULT) != State::Unknown, 30000);
        QTRY_VERIFY(!shielded().isEmpty());
        QTest::qWait(1000);
        qInfo() << "chain" << gate().network() << "tab" << hasTab() << "rows" << hasRows() << "shielded" << shielded() << "banner" << banner()
                << "YED" << w->balYed->text() << "yqrf:" << refusal("yqrf1" + B32) << "rqf:" << refusal("rqf" + B58) << "actions" << canSendYed();
        QCOMPARE(hasTab(), expect == "vault");
        QCOMPARE(hasRows(), expect == "vault");
    }
};

QTEST_MAIN(HideInactiveTest)
#include "hideinactive_test.moc"
