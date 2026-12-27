// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

// Offline QTest for Task CL-5: node rpcversion 15, getblockchaininfo.pqfeatures, and Bonsai
// addresses. Vectors are a byte-identical copy of ycash6 src/test/data/pq_bonsai_vectors.json
// (upgrade/pqready). The screen cases open a MainWindow against a loopback mock ycashd.

#include <QtTest>
#include <QCryptographicHash>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "addressbook.h"
#include "balancestablemodel.h"
#include "bonsaitab.h"
#include "connection.h"
#include "controller.h"
#include "datamodel.h"
#include "featuregate.h"
#include "mainwindow.h"
#include "settings.h"
#include "txtablemodel.h"
#include "ui_mainwindow.h"
#include "yellowbackcontroller.h"
#include "yellowbackrpc.h"
#include "zcashdrpc.h"

using json  = nlohmann::json;
using State = FeatureGate::State;

static json fixture(const QString& name) {
    QFile f(QFINDTESTDATA("data/blockchaininfo/" + name + ".json"));
    if (!f.open(QIODevice::ReadOnly)) return json(nullptr);
    return json::parse(f.readAll().toStdString(), nullptr, false);
}

static json bonsaiVectors() {
    QFile f(QFINDTESTDATA("data/pq_bonsai_vectors.json"));
    if (!f.open(QIODevice::ReadOnly)) return json(nullptr);
    return json::parse(f.readAll().toStdString(), nullptr, false);
}

static json infoAt(int version) {
    json info = json::parse(R"({
      "rpcversion": 15, "enabled": true, "network": "regtest", "height": 331,
      "chainHeight": 331, "startHeight": 103, "healthy": true, "unhealthyReason": ""
    })");
    info["rpcversion"] = version;
    return info;
}

struct MockNode {
    QTcpServer          server;
    QMap<QString, json> results;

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
        results["z_gettotalbalance"] = { {"transparent", "1.50"}, {"private", "0.00"}, {"total", "1.50"} };
        results["getwalletinfo"]     = { {"mnemonic_seedfp", std::string(64, 'a')}, {"yed_held", false}, {"yed_unlocked", false} };
        for (const char* m : { "z_listreceivedbyaddress", "listunspent", "z_listunspent", "z_listaddresses",
                               "getaddressesbyaccount", "listtransactions" })
            results[m] = json::array();
        results["z_getmigrationstatus"] = { {"enabled", false}, {"destination_address", ""}, {"unmigrated_amount", "0.00"},
                                            {"finalized_migrated_amount", "0.00"}, {"migration_txids", json::array()} };
        results["getinfo"] = { {"version", 6250070}, {"blocks", 305}, {"connections", 1}, {"testnet", false} };
        results["getblockchaininfo"] = fixture("beta7-regtest-before-use");
        results["yed_getinfo"] = { {"enabled", true}, {"rpcversion", 15}, {"network", "regtest"}, {"height", 305},
                                   {"chainHeight", 305}, {"healthy", true},
                                   {"upgrade", { {"name", "Vault"}, {"branchId", "6d5b7a31"}, {"status", "active"},
                                                 {"activationHeight", 150}, {"height", 305} }} };
        results["yed_getbalance"] = { {"confirmed", 0}, {"unconfirmed", 0} };
        results["yed_listpositions"] = json::array();
    }

    void answer(QTcpSocket* sock, const QByteArray& body) {
        const QString m = QString::fromStdString(json::parse(body.toStdString()).value("method", std::string()));
        const bool ok = results.contains(m);
        const json reply = ok
            ? json{ {"result", results[m]}, {"error", nullptr}, {"id", "someid"} }
            : json{ {"result", nullptr}, {"error", { {"code", -32601}, {"message", "Method not found"} }}, {"id", "someid"} };
        const QByteArray out = QByteArray::fromStdString(reply.dump());
        sock->write(QByteArray("HTTP/1.1 ") + (ok ? "200 OK" : "404 Not Found") +
                    "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\n\r\n" + out);
        sock->disconnectFromHost();
    }
};

class BonsaiTest : public QObject {
    Q_OBJECT

    QTemporaryDir home;
    std::unique_ptr<MockNode>   node;
    std::unique_ptr<MainWindow> w;

    void writeConf() {
        for (const char* dir : { "Library/Application Support/Ycash", ".ycash" }) {
            QDir(home.path()).mkpath(dir);
            QFile f(home.filePath(QString(dir) + "/ycash.conf"));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("rpcuser=u\nrpcpassword=p\nrpcport=" + QByteArray::number(node->server.serverPort()) + "\n");
        }
    }

    void open() {
        writeConf();
        w = std::make_unique<MainWindow>();
        w->show();
    }

    void close() {
        if (!w) return;
        w->getRPC()->getConnection()->shutdown();
        w->hide();
        w.release();
    }

    FeatureGate& gate() { return *w->getRPC()->getFeatureGate(); }
    bool hasBonsaiTab() { return w->ui->tabWidget->indexOf(static_cast<QWidget*>(w->bonsaiTab)) != -1; }
    QString refusalTo(const QString& from, const QString& to) {
        Tx tx;
        tx.fromAddr = from;
        tx.toAddrs << ToFields{ to, 1.0, "", "" };
        tx.fee = 0.00001;
        return w->doSendTxValidations(tx);
    }

private slots:
    void initTestCase() {
        QVERIFY(home.isValid());
        qputenv("HOME", home.path().toUtf8());
        qputenv("YECWALLET_TEST_ISOLATE", "1");
        QCOMPARE(QDir::homePath(), home.path());
        QCoreApplication::setOrganizationName("yecwallet-test");
        QCoreApplication::setApplicationName("bonsai_test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, home.path());
        for (const char* dir : { "Library/Application Support/ZcashParams", ".zcash-params" }) {
            QDir(home.path()).mkpath(dir);
            for (const char* f : { "sapling-output.params", "sapling-spend.params", "sprout-groth16.params" }) {
                QFile p(home.filePath(QString(dir) + "/" + f));
                QVERIFY(p.open(QIODevice::WriteOnly));
            }
        }
        Settings::init();
        Settings::getInstance()->setHeadless(true);
        Settings::getInstance()->setAllowFetchPrices(false);
        Settings::getInstance()->setCheckForUpdates(false);
    }

    void init() {
        QSettings().clear();
        node = std::make_unique<MockNode>();
    }

    void cleanup() {
        close();
        node.reset();
    }

    // (a) The handshake is a window: 9 to 15 are accepted, including 14, and 8 and 16 are refused.
    void rpcversionWindowAcceptsFourteenAndFifteen() {
        QCOMPARE(YellowbackRpc::RPC_VERSION, 15);
        QCOMPARE(YellowbackRpc::MIN_RPC_VERSION, 9);
        QCOMPARE(Settings::getYellowbackRpcVersion(), 15);
        QCOMPARE(Settings::getYellowbackMinRpcVersion(), 9);

        for (int v : { 9, 10, 11, 12, 13, 14, 15 }) {
            YellowbackController ctl(nullptr, nullptr);
            json info = infoAt(v);
            ctl.feed(info, json(nullptr), json(nullptr), json(nullptr), json(nullptr), json(nullptr), json(nullptr));
            QVERIFY2(ctl.isVersionOk(), qPrintable(QString::number(v)));
        }
        for (int v : { 8, 16 }) {
            YellowbackController ctl(nullptr, nullptr);
            json info = infoAt(v);
            ctl.feed(info, json(nullptr), json(nullptr), json(nullptr), json(nullptr), json(nullptr), json(nullptr));
            QVERIFY2(!ctl.isVersionOk(), qPrintable(QString::number(v)));
            QVERIFY(ctl.unavailableReason().contains("versions 9 to 15"));
            QVERIFY(ctl.unavailableReason().contains(QString("version %1").arg(v)));
        }
    }

    // (b) pqfeatures: a client decides by nextblock alone; a missing entry is not available.
    void pqfeaturesFollowNextblock() {
        FeatureGate g;
        QVERIFY(g.pqFeaturesText().isEmpty());

        QVERIFY(g.applyBlockchainInfo(fixture("beta7-regtest-before-use")));
        QCOMPARE(g.state(FeatureGate::SHARED), State::Scheduled);
        QCOMPARE(g.state(FeatureGate::MULTISIG), State::Scheduled);
        QCOMPARE(g.state(FeatureGate::BONSAI), State::Scheduled);
        QVERIFY(!g.isActive(FeatureGate::BONSAI));
        const QString before = g.pqFeaturesText();
        QVERIFY(before.contains("Shared signatures off"));
        QVERIFY(before.contains("Shared addresses off"));
        QVERIFY(before.contains("Bonsai off"));

        QVERIFY(g.applyBlockchainInfo(fixture("beta7-regtest-in-use")));
        QVERIFY(g.isActive(FeatureGate::SHARED));
        QVERIFY(g.isActive(FeatureGate::MULTISIG));
        QVERIFY(!g.isActive(FeatureGate::BONSAI));          // the in-use fixture has no bonsai entry
        QCOMPARE(g.state(FeatureGate::BONSAI), State::NotSet);
        const QString inUse = g.pqFeaturesText();
        QVERIFY(inUse.contains("Shared signatures on"));
        QVERIFY(inUse.contains("Shared addresses on"));
        QVERIFY(inUse.contains("Bonsai off"));

        json on = fixture("beta7-regtest-before-use");
        on["pqfeatures"]["bonsai"]["nextblock"] = true;
        on["pqfeatures"]["sharedsignatures"]["nextblock"] = true;
        on["pqfeatures"]["multisig"]["nextblock"] = true;
        QVERIFY(g.applyBlockchainInfo(on));
        QVERIFY(g.isActive(FeatureGate::BONSAI));
        QVERIFY(g.pqFeaturesText().contains("Bonsai on"));

        json missing = fixture("ycash6-regtest-pqready-only");
        QVERIFY(g.applyBlockchainInfo(missing));
        QCOMPARE(g.state(FeatureGate::BONSAI), State::NotSet);
        QVERIFY(!g.isActive(FeatureGate::BONSAI));
    }

    void bonsaiTabHiddenWhenOffAndShownWhenOn() {
        node->results["getblockchaininfo"] = fixture("beta7-regtest-before-use");
        open();
        QTRY_COMPARE(gate().tipHeight(), 305);
        QTRY_VERIFY(!w->balPqFeatures->isHidden());
        QVERIFY(w->balPqFeatures->text().contains("Bonsai off"));
        QVERIFY(!hasBonsaiTab());

        json on = fixture("beta7-regtest-before-use");
        on["blocks"] = 321;
        on["headers"] = 321;
        on["pqfeatures"]["bonsai"]["nextblock"] = true;
        on["pqfeatures"]["sharedsignatures"]["nextblock"] = true;
        on["pqfeatures"]["multisig"]["nextblock"] = true;
        node->results["getblockchaininfo"] = on;
        node->results["getinfo"]["blocks"] = 321;
        w->getRPC()->refresh();
        QTRY_COMPARE(gate().tipHeight(), 321);
        QTRY_VERIFY(hasBonsaiTab());
        QVERIFY(w->balPqFeatures->text().contains("Bonsai on"));
        auto* status = w->bonsaiTab->findChild<QLabel*>("lblBonsaiStatus");
        QVERIFY(status != nullptr);
        QVERIFY(status->text().contains("Bonsai is on"));

        node->results["getblockchaininfo"] = fixture("beta7-regtest-in-use");
        w->getRPC()->refresh();
        QTRY_VERIFY(!gate().isActive(FeatureGate::BONSAI));
        QTRY_VERIFY(!hasBonsaiTab());
        QVERIFY(w->balPqFeatures->text().contains("Bonsai off"));
    }

    // (c) Bonsai addresses from the node's vectors, shown in balances and history.
    void bonsaiVectorsRecognised() {
        QFile f(QFINDTESTDATA("data/pq_bonsai_vectors.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray raw = f.readAll();
        QCOMPARE(raw.size(), 764189);
        QCOMPARE(QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex(),
                 QByteArray("3559a45209da5d471b9454fb88238586d35e7a2e8bfe4319ac4b301377b71a75"));
        const json v = json::parse(raw.toStdString());
        QCOMPARE(QString::fromStdString(v["format"].get<std::string>()), QString("ycash-pq-bonsai-vectors-1"));
        QCOMPARE((int)v["scheme"].get<int>(), 3);
        QCOMPARE((int)v["keys"].size(), 6);
        QCOMPARE((int)v["invalid_addresses"].size(), 24);

        for (const auto& key : v["keys"]) {
            for (const char* net : { "main", "test", "regtest" }) {
                const QString a = QString::fromStdString(key["addresses"][net].get<std::string>());
                QVERIFY2(Settings::isBonsaiAddress(a), qPrintable(a));
                QVERIFY2(Settings::isValidAddress(a), qPrintable(a));
                QVERIFY2(!Settings::isPQTAddress(a), qPrintable(a));
                QVERIFY2(!Settings::isTAddress(a), qPrintable(a));
                QCOMPARE(Settings::displayAddress(a), a + " (Bonsai)");
                QCOMPARE(FeatureGate::featureOf(a).value_or(FeatureGate::PQREADY), FeatureGate::BONSAI);
                QVERIFY(AddressBook::isBookAddress(a));
            }
        }
        // Mainnet sqb is Bonsai, not a transparent s-address
        const QString mainSqb = QString::fromStdString(v["keys"][0]["addresses"]["main"].get<std::string>());
        QVERIFY(mainSqb.startsWith("sqb"));
        QVERIFY(Settings::isBonsaiAddress(mainSqb));
        QVERIFY(!Settings::isTAddress(mainSqb));

        for (const auto& c : v["invalid_addresses"]) {
            const QString a = QString::fromStdString(c["address"].get<std::string>());
            const std::string reason = c["reason"].get<std::string>();
            if (reason == "network-main" || reason == "network-test" || reason == "network-regtest"
                || reason == "no-bonsai-height")
                continue;   // still a Bonsai address; the node refuses these on this network or height
            QVERIFY2(!Settings::isBonsaiAddress(a), qPrintable(a + " (" + QString::fromStdString(reason) + ")"));
        }
        const QString badChecksum = QStringLiteral("sqb2eq4ebJfMmF1dtsV1xs7uoAmpzqArUm4cJ5ukL8HwmQomC7b22");
        QVERIFY(!Settings::isBonsaiAddress(badChecksum));
        QVERIFY(!Settings::isValidAddress(badChecksum));
        QVERIFY(!Settings::isTAddress(badChecksum));
        QVERIFY(!Settings::isBonsaiAddress("sqf" + QString(50, '2')));
        QVERIFY(!Settings::isBonsaiAddress("sqk" + QString(50, '2')));
    }

    void bonsaiStaysOutOfTAddressLists() {
        const json v = bonsaiVectors();
        const QString bonsai = QString::fromStdString(v["keys"][0]["addresses"]["regtest"].get<std::string>());
        const QString mainSqb = QString::fromStdString(v["keys"][0]["addresses"]["main"].get<std::string>());
        const QString taddr  = "s1" + QString(33, '3');
        node->results["getaddressesbyaccount"] = json::array({ taddr.toStdString(), bonsai.toStdString(), mainSqb.toStdString() });
        node->results["listunspent"] = json::array({
            { {"address", taddr.toStdString()}, {"txid", QString(64, 'b').toStdString()}, {"amount", 1.0}, {"confirmations", 10}, {"spendable", true} },
            { {"address", bonsai.toStdString()}, {"txid", QString(64, 'c').toStdString()}, {"amount", 1.25}, {"confirmations", 10}, {"spendable", true} },
        });

        open();
        QTRY_VERIFY(w->getRPC()->getModel()->getAllTAddresses().contains(taddr));
        const QList<QString> listed = w->getRPC()->getModel()->getAllTAddresses();
        QVERIFY(!listed.contains(bonsai));
        QVERIFY(!listed.contains(mainSqb));

        w->ui->rdioTAddr->setChecked(true);
        w->updateTAddrCombo(true);
        QStringList receive;
        for (int i = 0; i < w->ui->listReceiveAddresses->count(); i++)
            receive << w->ui->listReceiveAddresses->itemText(i);
        QVERIFY(receive.contains(taddr));
        QVERIFY(!receive.contains(bonsai));
        QVERIFY(!receive.contains(mainSqb));
        QVERIFY(!receive.contains(bonsai + " (Bonsai)"));
    }

    void balancesAndHistoryShowBonsai() {
        const json v = bonsaiVectors();
        QVERIFY(v.is_object());
        const QString bonsai = QString::fromStdString(v["keys"][0]["addresses"]["regtest"].get<std::string>());
        const QString p2pkh  = "s1" + QString(33, '3');

        BalancesTableModel balances(nullptr);
        QMap<QString, double> map;
        map[bonsai] = 1.25;
        map[p2pkh]  = 2.50;
        balances.setNewData(map, {});
        QCOMPARE(balances.rowCount(QModelIndex()), 2);
        QStringList shown;
        for (int r = 0; r < balances.rowCount(QModelIndex()); r++)
            shown << balances.data(balances.index(r, 0), Qt::DisplayRole).toString();
        QVERIFY(shown.contains(bonsai + " (Bonsai)"));
        QVERIFY(shown.contains(p2pkh) || shown.contains(AddressBook::addLabelToAddress(p2pkh)));
        QCOMPARE(AddressBook::addressFromAddressLabel(bonsai + " (Bonsai)"), bonsai);

        TxTableModel history(nullptr);
        TransactionItem row{ "receive", 1, bonsai, QString(64, 'a'), 1.25, 3, "", "" };
        history.addTData({ row });
        QCOMPARE(history.rowCount(QModelIndex()), 1);
        QCOMPARE(history.data(history.index(0, TxTableModel::Address), Qt::DisplayRole).toString(), bonsai + " (Bonsai)");
        QCOMPARE(history.getAddr(0), bonsai);
    }

    void sendToBonsaiOnlyWhenOnAndNeverFromBonsai() {
        const json v = bonsaiVectors();
        const QString bonsai = QString::fromStdString(v["keys"][0]["addresses"]["regtest"].get<std::string>());
        const QString from   = "s1" + QString(33, '3');

        node->results["getblockchaininfo"] = fixture("beta7-regtest-before-use");
        open();
        QTRY_COMPARE(gate().tipHeight(), 305);
        QVERIFY(!gate().isActive(FeatureGate::BONSAI));
        QVERIFY(refusalTo(from, bonsai).contains("Bonsai"));
        QVERIFY(refusalTo(bonsai, from).contains("does not spend"));

        json on = fixture("beta7-regtest-before-use");
        on["pqfeatures"]["bonsai"]["nextblock"] = true;
        node->results["getblockchaininfo"] = on;
        w->getRPC()->refresh();
        QTRY_VERIFY(gate().isActive(FeatureGate::BONSAI));
        QCOMPARE(refusalTo(from, bonsai), QString());
        QVERIFY(refusalTo(bonsai, from).contains("does not spend"));
    }
    // CL-5 step 2: the payee names its scheme by the third character; a ybb... string is no YED address.
    void payeeSchemeTableAndNoBonsaiYed() {
        const QString tail(50, 'A');
        QCOMPARE(YellowbackController::describePayee("rqb" + tail), "rqb" + tail + " (post-quantum, Bonsai)");
        QCOMPARE(YellowbackController::describePayee("tqk" + tail), "tqk" + tail + " (post-quantum, shared, FN-DSA-512)");
        QCOMPARE(YellowbackController::describePayee("sqf" + tail), "sqf" + tail + " (post-quantum, FN-DSA-512)");
        for (const QString net : { "main", "test", "regtest" }) {
            const QString yb = net == "main" ? "ybb" : net == "test" ? "ytb" : "yrb";
            QVERIFY2(!YellowbackController::looksLikeYellowbackAddressOn(net, yb + tail), qPrintable(net));
            QVERIFY(YellowbackController::looksLikeYellowbackAddressOn(net, (net == "main" ? "ybf" : net == "test" ? "ytf" : "yrf") + tail));
        }
    }

    // CL-5 step 3: the tab is "Bonsai (test networks only)", never on mainnet, and shows the node's signature count.
    void bonsaiTestNetworksOnlyWithSignatureCount() {
        const QString bonsai = QString::fromStdString(bonsaiVectors()["keys"][0]["addresses"]["regtest"].get<std::string>());
        json on = fixture("beta7-regtest-before-use");
        on["pqfeatures"]["bonsai"]["nextblock"] = true;
        node->results["getblockchaininfo"] = on;
        node->results["validateaddress"] = { {"isvalid", true}, {"address", bonsai.toStdString()}, {"pqscheme", 3},
                                             {"pqsignatures", { {"used", 1100000}, {"limit", 2097152}, {"mode", "regular"}, {"exact", true} }} };
        node->results["getnewaddress"] = bonsai.toStdString();
        open();
        QTRY_VERIFY(hasBonsaiTab());
        const int at = w->ui->tabWidget->indexOf(w->bonsaiTab);
        QCOMPARE(w->ui->tabWidget->tabText(at), QString("Bonsai (test networks only)"));
        w->bonsaiTab->findChild<QPushButton*>("btnBonsaiNewAddr")->click();
        auto* sigs = w->bonsaiTab->findChild<QLabel*>("lblBonsaiSignatures");
        QTRY_VERIFY(sigs->text().contains("1100000 of 2097152 signatures used"));
        QVERIFY(sigs->text().contains("warning"));
        QVERIFY(!BonsaiTab::signaturesText(bonsai, 1048575, 2097152).contains("warning"));
        QVERIFY(BonsaiTab::signaturesText(bonsai, 1048576, 2097152).contains("warning"));

        json main = on;
        main["chain"] = "main";
        node->results["getblockchaininfo"] = main;
        w->getRPC()->refresh();
        QTRY_COMPARE(gate().chain(), QString("main"));
        QTRY_VERIFY(!hasBonsaiTab());
    }
};

QTEST_MAIN(BonsaiTest)
#include "bonsai_test.moc"
