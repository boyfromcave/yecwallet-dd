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
        for (const char* m : { "listunspent", "z_listunspent", "z_listaddresses", "getaddressesbyaccount", "listtransactions" })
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
        sock->write(QByteArray("HTTP/1.1 ") + (ok ? "200 OK" : "404 Not Found") +
                    "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\n\r\n" + out);
        sock->disconnectFromHost();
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
        results["getblockchaininfo"] = { {"chain", "regtest"}, {"blocks", blocks}, {"verificationprogress", 1.0},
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
        QVERIFY(w->balYed->text().contains("12.34"));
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

    // The node says that the wallet held YED, and nothing is recorded here
    void heldYedOfUnknownAmount() {
        node->chain(5, { { "PQReady", 110 } });
        node->results["getwalletinfo"]["yed_held"] = true;
        open();
        QTRY_VERIFY(hasTab());
        QVERIFY(w->balYed->text().contains("amount is not known"));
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
        QTest::newRow("active, no account") << 96  << "{}"                            << false << "" << "";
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
        const auto t = Controller::shieldedText(reply, g, upcoming);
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
