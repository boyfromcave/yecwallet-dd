// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

// Offline QTest for FeatureGate: which upgrades the connected node's network has. Runs under
// QT_QPA_PLATFORM=offscreen with no node. The replies in tests/data/blockchaininfo name their origin
// in "_fixture"; the call cases put a real Connection in front of a loopback mock ycashd.

#include <QtTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "connection.h"
#include "featuregate.h"
#include "yellowbackcontroller.h"

using json  = nlohmann::json;
using State = FeatureGate::State;

static const QString B58(50, '2');       // 50 characters of the Base58 alphabet
static const QString B32(60, 'q');       // and of the Bech32 one

// ── The mock ycashd: one connection per request, answers from a table, records the methods ──
struct MockNode {
    QTcpServer              server;
    QStringList             methods;
    QMap<QString, json>     results;     // a method that is not here fails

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
};

struct Wire {
    MockNode                    node;
    std::unique_ptr<Connection> conn;
    int                         replies = 0;
    Wire() {
        auto req = new QNetworkRequest(QUrl(QString("http://127.0.0.1:%1/").arg(node.server.serverPort())));
        req->setHeader(QNetworkRequest::ContentTypeHeader, "text/plain");
        conn = std::make_unique<Connection>(nullptr, new QNetworkAccessManager(), req, std::make_shared<ConnectionConfig>());
        conn->nodeVersion = 6250000;
    }
    void poll(FeatureGate& g, bool testnet, int blocks) {
        g.poll(conn.get(), testnet, blocks, [this]() { replies++; });
    }
};

class FeatureGateTest : public QObject {
    Q_OBJECT

    QTemporaryDir settingsDir;

    static json fixture(const QString& name) {
        QFile f(QFINDTESTDATA("data/blockchaininfo/" + name + ".json"));
        if (!f.open(QIODevice::ReadOnly)) return json(nullptr);
        return json::parse(f.readAll().toStdString(), nullptr, false);
    }

    static json edited(const QString& name, const std::function<void(json&)>& edit) {
        json j = fixture(name);
        edit(j);
        return j;
    }

    static QString show(const FeatureGate& g) {
        QStringList l;
        for (int i = 0; i < FeatureGate::FEATURE_COUNT; i++) {
            const auto f = FeatureGate::Feature(i);
            const QString h = g.height(f) < 0 ? "" : QString::number(g.height(f));
            switch (g.state(f)) {
                case State::Unknown:   l << "?" + h; break;
                case State::NotSet:    l << "N" + h; break;
                case State::Scheduled: l << "S" + h; break;
                case State::Active:    l << "A" + h; break;
            }
        }
        return l.join(' ');
    }

private slots:
    void initTestCase() {
        QCoreApplication::setOrganizationName("yecwallet-test");
        QCoreApplication::setApplicationName("featuregate_test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        QVERIFY(QSettings().fileName().startsWith(settingsDir.path()));
    }

    void init() { QSettings().clear(); }

    // PQREADY VAULT YUGEN SHARED MULTISIG BONSAI: ? unknown, N not set, S scheduled, A active, and the height
    void states_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("expected");
        auto row = [](const char* name, const char* expected) { QTest::newRow(name) << QString(name) << QString(expected); };
        row("ycash6-mainnet-pqready-scheduled",  "S3150000 N N N N N");
        row("ycash6-mainnet-pqready-active",     "A3150000 N N N N N");
        row("kogany-mainnet-pqready-only",       "S3150000 N N N N N");
        row("ycash6-testnet-slow",               "A3090000 S3110000 N N N N");      // its own branch IDs
        row("ycash6-testnet-fast",               "A510400 A510400 A513488 N N N");
        row("kogany-testnet-fast",               "A510400 A510400 A513488 N N N");  // no PQReady entry
        row("kogany-regtest-vault-scheduled",    "S150 S150 N N N N");              // no PQReady entry
        row("ycash6-regtest-pqready-only",       "S110 N N N N N");
        row("ycash6-regtest-vault-tip-140",      "A110 S150 S208 N N N");
        row("ycash6-regtest-vault-tip-149",      "A110 A150 S208 N N N");           // one block below Vault
        row("ycash6-regtest-one-height-tip-111", "A112 A112 A112 N N N");           // nextblock names Yugen only
        row("ycash6-regtest-disabled",           "S110 N N N N N");
        row("beta7-regtest-before-use",          "A110 A150 A208 S310 S310 S320");
        row("beta7-regtest-in-use",              "A110 A150 A208 A310 A310 N");
    }
    void states() {
        QFETCH(QString, name);
        QFETCH(QString, expected);
        FeatureGate g;
        QCOMPARE(show(g), QString("? ? ? ? ? ?"));
        QVERIFY(g.applyBlockchainInfo(fixture(name)));
        QCOMPARE(show(g), expected);
    }

    // Scenarios 1 to 3 of contrib/beta7-regtest/run.py, recorded on ycashd (regtest-run-*) and on koganyd + yewd
    // (scenario 7, kogany-regtest-run-*) at the same heights: the gate reads both nodes' answers the same way, and both
    // nodes answer the same upgrades.<id>.status (PQREADY Vault Yugen; "-" no entry). The gate alone cannot pin the
    // status: a pending upgrade at or below the next block reads as active (pendingAtNextBlock), so it is compared here.
    void koganyParity_data() {
        QTest::addColumn<QString>("point");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("statuses");
        auto row = [](const char* point, const char* expected, const char* statuses) {
            QTest::newRow(point) << QString(point) << QString(expected) << QString(statuses);
        };
        row("s1-105", "S110 N N S110 S110 N", "pending - -");
        row("s1-111", "A110 N N A110 A110 N", "active - -");
        row("s2-140", "A110 S150 N A110 A110 N", "active pending -");
        row("s2-149", "A110 A150 N A110 A110 N", "active pending -");       // one block below Vault: next block counts as active
        row("s2-150", "A110 A150 N A110 A110 N", "active active -");
        row("s3-192", "A110 A150 S208 A110 A110 N", "active active pending");
        row("s3-208", "A110 A150 A208 A110 A110 N", "active active active");
    }
    void koganyParity() {
        QFETCH(QString, point);
        QFETCH(QString, expected);
        QFETCH(QString, statuses);
        for (const char* line : { "ycash6", "kogany" }) {
            const json reply = fixture(QString(line) + "-regtest-run-" + point);
            FeatureGate g;
            QVERIFY(g.applyBlockchainInfo(reply));
            QCOMPARE(show(g), expected);
            QStringList got;
            for (const char* id : { "50515231", "6d5b7a31", "59474e30" }) {
                const auto u = reply["upgrades"].find(id);
                got << (u == reply["upgrades"].end() ? QString("-") : QString::fromStdString((*u)["status"].get<std::string>()));
            }
            QCOMPARE(got.join(' '), statuses);
        }
    }

    // The rule a status alone does not decide: the wallet builds and checks a transaction for the next block, so an
    // upgrade the node reports "pending" whose activation height is at most blocks + 1 is active for the wallet (at
    // blocks 149 ycashd and koganyd both say "pending" for Vault at 150, and the next block is Vault's). One block
    // further away it is scheduled.
    void pendingAtNextBlock() {
        auto vaultPendingAt = [](int blocks) {
            return edited("ycash6-regtest-run-s2-149", [=](json& j) {
                j["blocks"] = blocks;
                j["consensus"]["nextblock"] = "50515231";
                j["upgrades"]["6d5b7a31"]["status"] = "pending";
            });
        };
        FeatureGate g;
        QVERIFY(g.applyBlockchainInfo(vaultPendingAt(149)));
        QCOMPARE(g.state(FeatureGate::VAULT), State::Active);
        QVERIFY(g.applyBlockchainInfo(vaultPendingAt(148)));
        QCOMPARE(g.state(FeatureGate::VAULT), State::Scheduled);
        QCOMPARE(g.height(FeatureGate::VAULT), 150);
    }

    void oldNodeWithoutUpgrades() {
        FeatureGate g;
        QVERIFY(g.applyBlockchainInfo(edited("ycash6-regtest-pqready-only", [](json& j) { j.erase("upgrades"); j.erase("consensus"); })));
        QCOMPARE(show(g), QString("N N N N N N"));
    }

    // Names are compared without case, and a wrong type counts as absent instead of throwing
    void lenientReading() {
        FeatureGate g;
        QVERIFY(g.applyBlockchainInfo(edited("ycash6-regtest-vault-tip-140", [](json& j) { j["upgrades"]["6d5b7a31"]["name"] = "VAULT"; })));
        QCOMPARE(show(g), QString("A110 S150 S208 N N N"));
        QVERIFY(g.applyBlockchainInfo(edited("ycash6-regtest-vault-tip-140", [](json& j) {
            j["upgrades"]["6d5b7a31"] = "x"; j["upgrades"]["59474e30"]["activationheight"] = "208";
            j["pqfeatures"] = json::array({1}); j["consensus"] = nullptr; j["saplingNoDeposit"] = 5; j["chain"] = 1; })));
        QCOMPARE(show(g), QString("A110 N S N N N"));
        for (const json& bad : { json(nullptr), json::array(), json("x"), json::object(), json{ {"blocks", "7"} },
                                json{ {"blocks", 7} }, json{ {"blocks", 7}, {"verificationprogress", "1.0"} },
                                json{ {"blocks", 7}, {"verificationprogress", nullptr} } })
            QVERIFY(!g.applyBlockchainInfo(bad));
        QCOMPARE(show(g), QString("A110 N S N N N"));
    }

    void saplingNoDeposit() {
        FeatureGate g;
        QVERIFY(!g.saplingNoDeposit());
        g.applyBlockchainInfo(fixture("ycash6-testnet-fast"));                  // saplingWithdrawOnly
        QVERIFY(g.saplingNoDeposit());
        QCOMPARE(g.saplingNoDeposit()->height, 536224);
        QVERIFY(g.saplingNoDeposit()->nextblock);
        g.applyBlockchainInfo(fixture("beta7-regtest-in-use"));                 // saplingNoDeposit
        QCOMPARE(g.saplingNoDeposit()->height, 500);
        QVERIFY(!g.saplingNoDeposit()->nextblock);
        g.applyBlockchainInfo(edited("beta7-regtest-in-use", [](json& j) { j["saplingWithdrawOnly"] = { {"height", 7}, {"nextblock", true} }; }));
        QCOMPARE(g.saplingNoDeposit()->height, 500);                            // the new name wins
        g.applyBlockchainInfo(fixture("ycash6-regtest-pqready-only"));
        QVERIFY(!g.saplingNoDeposit());
    }

    // ── Signals ───────────────────────────────────────────────────────────────────────────
    void signalsOnChangeOnly() {
        FeatureGate g;
        g.applyBlockchainInfo(fixture("ycash6-regtest-vault-tip-149"));
        QSignalSpy changed(&g, &FeatureGate::featureStateChanged);
        QSignalSpy countdown(&g, &FeatureGate::countdownChanged);
        g.applyBlockchainInfo(fixture("ycash6-regtest-vault-tip-149"));
        QCOMPARE(changed.count(), 0);
        QCOMPARE(countdown.count(), 0);

        // A reorganisation below the height: one signal, and the countdown is back
        g.applyBlockchainInfo(fixture("ycash6-regtest-vault-tip-140"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed[0][0].value<FeatureGate::Feature>(), FeatureGate::VAULT);
        QCOMPARE(changed[0][1].value<State>(), State::Active);
        QCOMPARE(changed[0][2].value<State>(), State::Scheduled);
        QCOMPARE(countdown.count(), 1);
        QCOMPARE(g.blocksLeft(FeatureGate::VAULT), 10);

        // A new release moves the height: still scheduled, only the countdown changes
        g.applyBlockchainInfo(edited("ycash6-regtest-vault-tip-140", [](json& j) { j["upgrades"]["6d5b7a31"]["activationheight"] = 160; }));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(countdown.count(), 2);
        QCOMPARE(g.blocksLeft(FeatureGate::VAULT), 20);

        // The node was started again without Vault and Yugen
        g.applyBlockchainInfo(edited("ycash6-regtest-vault-tip-140", [](json& j) { j["upgrades"].erase("6d5b7a31"); j["upgrades"].erase("59474e30"); }));
        QCOMPARE(changed.count(), 3);
        QCOMPARE(show(g), QString("A110 N N N N N"));

        // Every state is in place when the first signal goes out
        QString seen;
        connect(&g, &FeatureGate::featureStateChanged, &g, [&]() { if (seen.isEmpty()) seen = show(g); });
        g.reset();
        QCOMPARE(seen, QString("? ? ? ? ? ?"));
    }

    void countdownText() {
        FeatureGate g;
        g.applyBlockchainInfo(fixture("ycash6-regtest-vault-tip-140"));
        const QDateTime now(QDate(2026, 12, 23), QTime(10, 0));
        QCOMPARE(g.countdown(FeatureGate::YUGEN, now), QString("height 208 (about 68 blocks, around 2026-12-23 11:25)"));
        QCOMPARE(g.countdown(FeatureGate::PQREADY, now), QString(""));
        QCOMPARE(g.countdown(FeatureGate::BONSAI, now), QString(""));
        QCOMPARE(g.blocksLeft(FeatureGate::PQREADY), 0);
    }

    void countdownWhileSyncing() {
        FeatureGate g;
        const QDateTime now(QDate(2026, 12, 23), QTime(10, 0));
        auto at = [&](int blocks, double progress, int estimated) {
            g.applyBlockchainInfo(edited("ycash6-regtest-vault-tip-140", [=](json& j) {
                j["blocks"] = blocks; j["verificationprogress"] = progress; j["estimatedheight"] = estimated; }));
        };
        at(100, 0.5, 180);
        QCOMPARE(g.countdown(FeatureGate::VAULT, now), QString("height 150 (the network has probably passed it; this node is still syncing, at height 100)"));
        QCOMPARE(g.countdown(FeatureGate::YUGEN, now), QString("height 208 (about 28 blocks, around 2026-12-23 10:35)"));
        QCOMPARE(g.blocksLeft(FeatureGate::VAULT), 0);
        QSignalSpy countdown(&g, &FeatureGate::countdownChanged);
        at(100, 0.5, 190);                                                      // the same tip
        QCOMPARE(countdown.count(), 1);
        QCOMPARE(g.blocksLeft(FeatureGate::YUGEN), 18);
        at(100, 0.5, 100);                                                      // no estimate
        QCOMPARE(g.countdown(FeatureGate::VAULT, now), QString("height 150 (this node is still syncing, at height 100)"));
        QCOMPARE(g.blocksLeft(FeatureGate::VAULT), -1);
        // From the saved heights alone it is not known whether the node is syncing
        FeatureGate saved;
        saved.restoreSaved("regtest", 120);
        QCOMPARE(saved.countdown(FeatureGate::VAULT, now), QString("height 150 (this node is at height 120)"));
    }

    // ── Addresses ─────────────────────────────────────────────────────────────────────────
    void addressShapes() {
        // The address versions of the beta7 contract give the prefixes the gate looks for
        for (auto [version, prefix] : { std::pair{ "4DDC8C", "sqb" }, std::pair{ "4F64A1", "tqb" }, std::pair{ "4C5477", "rqb" },
                                        std::pair{ "4DDD99", "sqk" }, std::pair{ "4F65AE", "tqk" }, std::pair{ "4C5584", "rqk" } })
            QCOMPARE(YellowbackController::prefixForVersion(version, 32), QString(prefix));

        QString net;
        auto is = [&](const QString& a, FeatureGate::Feature f, const char* n) {
            net.clear();
            return FeatureGate::featureOf(a, &net) == f && net == n;
        };
        QVERIFY(is("sqf" + B58, FeatureGate::PQREADY, "main"));
        QVERIFY(is(" tqs" + B58 + "\n", FeatureGate::PQREADY, "test"));
        QVERIFY(is("rqk" + B58, FeatureGate::MULTISIG, "regtest"));
        QVERIFY(is("tqb" + B58, FeatureGate::BONSAI, "test"));
        QVERIFY(is("yqf1" + B32, FeatureGate::YUGEN, "main"));
        QVERIFY(is("yqtf1" + B32, FeatureGate::YUGEN, "test"));
        QVERIFY(is("yqrf1" + B32, FeatureGate::YUGEN, "regtest"));
        QVERIFY(is("ybs" + B58, FeatureGate::VAULT, "main"));
        QVERIFY(is("yt" + QString(33, '3'), FeatureGate::VAULT, "test"));
        for (const QString& a : { QString(), QString("hello"), "s1" + QString(33, '3'), "ys1" + QString(75, 'q'),
                                  "sqf" + B58 + "2", "sqx" + B58, QString("yqk1" + B32) })
            QVERIFY2(!FeatureGate::featureOf(a), qPrintable(a));
    }

    void refusals() {
        FeatureGate g;
        const QString pq = "rqf" + B58, yugen = "yqrf1" + B32, yed = "yrf" + B58, shared = "rqk" + B58, bonsai = "rqb" + B58;

        // Nothing read yet: refused, without a claim about the network
        for (const QString& a : { pq, yugen, yed, shared, bonsai })
            QVERIFY(g.refusalFor(a).contains("not yet learned"));

        g.applyBlockchainInfo(fixture("ycash6-regtest-pqready-only"));
        QVERIFY(g.refusalFor(pq).startsWith("This is a post-quantum address. Post-quantum addresses start at height 110 (about 105 blocks, around "));
        QCOMPARE(g.refusalFor(yugen), QString("This is a Yugen address. Yugen is not active on this network, so it cannot be paid yet."));
        QCOMPARE(g.refusalFor(yed), QString("This is a YED address (Yellowback). Yellowback is not active on this network."));
        QCOMPARE(g.refusalFor(shared), QString("This is a shared address (k of n). Shared addresses are not active on this network, so it cannot be paid yet."));
        QCOMPARE(g.refusalFor(bonsai), QString("This is a Bonsai address (test networks only). Bonsai is not active on this network, so it cannot be paid yet."));
        QCOMPARE(g.refusalFor("s1" + QString(33, '3')), QString(""));
        QCOMPARE(g.refusalFor("not an address"), QString(""));

        g.applyBlockchainInfo(fixture("ycash6-regtest-vault-tip-140"));
        QCOMPARE(g.refusalFor(pq), QString(""));
        QCOMPARE(g.refusalFor(yed), QString(""));            // scheduled: may be saved; the YEC send form has its own text
        QVERIFY(g.refusalFor(yugen).startsWith("This is a Yugen address. Yugen starts at height 208 (about 68 blocks, around "));

        g.applyBlockchainInfo(fixture("beta7-regtest-before-use"));
        QVERIFY(g.refusalFor(shared).contains("start at height 310 (about 5 blocks"));
        QVERIFY(g.refusalFor(bonsai).contains("starts at height 320 (about 15 blocks"));
        g.applyBlockchainInfo(fixture("beta7-regtest-in-use"));
        for (const QString& a : { pq, yugen, yed, shared })
            QCOMPARE(g.refusalFor(a), QString(""));
        QVERIFY(!g.refusalFor(bonsai).isEmpty());
    }

    void refusalOfAnotherNetwork() {
        FeatureGate g;
        QCOMPARE(g.network(), QString());
        g.applyBlockchainInfo(fixture("ycash6-mainnet-pqready-active"));
        QCOMPARE(g.refusalFor("yqtf1" + B32), QString("This address belongs to another network (test). The connected node is on main."));
        QVERIFY(g.refusalFor("rqf" + B58).contains("another network (regtest)"));
        QCOMPARE(g.refusalFor("sqf" + B58), QString(""));
        QCOMPARE(g.network(), QString("main"));
        g.applyBlockchainInfo(fixture("ycash6-testnet-fast"));
        QCOMPARE(g.network(), QString("test-fast"));
        QVERIFY(g.refusalFor("yqf1" + B32).contains("another network (main)"));
        QCOMPARE(g.refusalFor("yqtf1" + B32), QString(""));
        // koganyd names its networks as ycashd does: a regtest address is foreign on its testnet
        g.applyBlockchainInfo(fixture("kogany-testnet-fast"));
        QCOMPARE(g.network(), QString("test-fast"));
        QVERIFY(g.refusalFor("yqrf1" + B32).contains("another network (regtest)"));
        for (const char* regtest : { "beta7-regtest-in-use", "kogany-regtest-vault-scheduled" }) {
            g.applyBlockchainInfo(fixture(regtest));
            QCOMPARE(g.network(), QString("regtest"));
            QVERIFY(g.refusalFor("tqf" + B58).contains("another network (test)"));
        }
    }

    // ── The call, and what happens when it fails ──────────────────────────────────────────
    void oneCallOnSuccess() {
        Wire w;
        FeatureGate g;
        w.node.results["getblockchaininfo"] = fixture("ycash6-regtest-vault-tip-140");
        for (int i = 1; i <= 3; i++) {
            w.poll(g, false, 140);
            QTRY_COMPARE(w.replies, i);
        }
        QTest::qWait(50);
        QCOMPARE(w.node.methods, QStringList({ "getblockchaininfo", "getblockchaininfo", "getblockchaininfo" }));
        QCOMPARE(show(g), QString("A110 S150 S208 N N N"));
    }

    void failedCallKeepsTheState() {
        Wire w;
        FeatureGate g;
        g.applyBlockchainInfo(fixture("ycash6-regtest-vault-tip-140"));
        QSignalSpy changed(&g, &FeatureGate::featureStateChanged);
        w.poll(g, false, 141);
        QTRY_COMPARE(w.node.methods, QStringList({ "getblockchaininfo", "yed_getactivation" }));   // both "Method not found"
        QTest::qWait(50);
        QCOMPARE(w.replies, 0);
        QCOMPARE(changed.count(), 0);
        QCOMPARE(show(g), QString("A110 S150 S208 N N N"));
    }

    // A reply that is no getblockchaininfo counts as a failed call: the caller, which would read it, is not called
    void rejectedReplyIsNotPassedOn_data() {
        QTest::addColumn<QString>("reply");
        QTest::newRow("null")              << "null";
        QTest::newRow("no blocks")         << R"({"verificationprogress":1.0})";
        QTest::newRow("no progress")       << R"({"blocks":140})";
        QTest::newRow("progress is null")  << R"({"blocks":140,"verificationprogress":null})";
        QTest::newRow("progress is text")  << R"({"blocks":140,"verificationprogress":"1.0"})";
        QTest::newRow("blocks is text")    << R"({"blocks":"140","verificationprogress":1.0})";
    }
    void rejectedReplyIsNotPassedOn() {
        QFETCH(QString, reply);
        Wire w;
        FeatureGate g;
        g.applyBlockchainInfo(fixture("ycash6-regtest-vault-tip-140"));
        w.node.results["getblockchaininfo"] = json::parse(reply.toStdString());
        w.poll(g, false, 140);
        QTRY_COMPARE(w.node.methods, QStringList({ "getblockchaininfo", "yed_getactivation" }));
        QTest::qWait(50);
        QCOMPARE(w.replies, 0);
        QCOMPARE(show(g), QString("A110 S150 S208 N N N"));
        QCOMPARE(g.tipHeight(), 140);
        w.node.results["getblockchaininfo"] = fixture("ycash6-regtest-vault-tip-149");
        w.poll(g, false, 149);
        QTRY_COMPARE(w.replies, 1);
        QCOMPARE(show(g), QString("A110 A150 S208 N N N"));
    }

    void syncing() {
        FeatureGate g;
        QVERIFY(!g.isSyncing());                                                // nothing read
        g.applyBlockchainInfo(edited("ycash6-testnet-slow", [](json& j) { j["verificationprogress"] = 0.5; j["estimatedheight"] = 3200000; }));
        QVERIFY(g.isSyncing());
        QCOMPARE(g.progress(), 0.5);
        QCOMPARE(g.estimatedHeight(), 3200000);
        g.applyBlockchainInfo(edited("ycash6-testnet-slow", [](json& j) { j["estimatedheight"] = "x"; }));
        QVERIFY(!g.isSyncing());
        QCOMPARE(g.estimatedHeight(), 0);

        // 99.99% of the chain is not all of it: the headers tell
        auto near = [&](const json& headers) {
            g.applyBlockchainInfo(edited("ycash6-testnet-slow", [&](json& j) { j["verificationprogress"] = 0.99995; j["headers"] = headers; }));
        };
        const int tip = g.tipHeight();
        near(tip);
        QVERIFY(g.isComplete() && !g.isSyncing() && g.completeAt(tip));
        near(tip + 2);
        QVERIFY(!g.isComplete() && !g.isSyncing() && !g.completeAt(tip));
        for (const json& headers : { json(tip + 100), json(-1), json(nullptr) }) {
            near(headers);
            QVERIFY(!g.isComplete() && g.isSyncing() && !g.completeAt(tip));
        }
    }

    void activationFallback() {
        Wire w;
        FeatureGate g;
        w.node.results["yed_getactivation"] = { {"name", "Vault"}, {"branchId", "6d5b7a31"}, {"status", "pending"}, {"activationHeight", 150}, {"height", 140} };
        w.poll(g, false, 140);
        QTRY_COMPARE(show(g), QString("S150 S150 ? ? ? ?"));
        w.node.results["yed_getactivation"]["height"] = 149;                    // the next block is Vault's
        w.poll(g, false, 149);
        QTRY_COMPARE(show(g), QString("A150 A150 ? ? ? ?"));
        g.applyActivation({ {"status", "active"}, {"activationHeight", 150}, {"height", 160} });
        QCOMPARE(show(g), QString("A150 A150 ? ? ? ?"));
        g.applyActivation(json(nullptr));
        g.applyActivation({ {"status", "pending"} });
        QCOMPARE(show(g), QString("A150 A150 ? ? ? ?"));
    }

    // The state of an earlier session stands in until the first good reply, per network
    void savedState() {
        { FeatureGate g; g.applyBlockchainInfo(fixture("ycash6-testnet-slow")); }
        { FeatureGate g; g.applyBlockchainInfo(fixture("ycash6-mainnet-pqready-scheduled")); }
        QCOMPARE(QSettings().value("upgrades/main/PQReady").toInt(), 3150000);
        QCOMPARE(QSettings().value("upgrades/main/Vault").toInt(), -1);
        QCOMPARE(QSettings().value("upgrades/test-slow/Vault").toInt(), 3110000);

        Wire w;
        FeatureGate g;
        w.poll(g, true, 3109998);
        QTRY_COMPARE(show(g), QString("A3090000 S3110000 N N N N"));
        FeatureGate later;
        w.poll(later, true, 3109999);                                           // judged at the tip of now
        QTRY_COMPARE(show(later), QString("A3090000 A3110000 N N N N"));
        FeatureGate mainnet;
        w.poll(mainnet, false, 3140000);
        QTRY_COMPARE(show(mainnet), QString("S3150000 N N N N N"));
        // A good reply replaces it
        mainnet.applyBlockchainInfo(fixture("ycash6-mainnet-pqready-active"));
        QCOMPARE(show(mainnet), QString("A3150000 N N N N N"));
        // Nothing saved for a chain: unknown stays unknown
        FeatureGate other;
        other.restoreSaved("regtest", 5);
        QCOMPARE(show(other), QString("? ? ? ? ? ?"));
    }

    // Two testnets have their own heights: neither replaces the other's, and neither stands in for the other
    void savedStatePerTestnet() {
        { FeatureGate g; g.applyBlockchainInfo(fixture("ycash6-testnet-slow")); }
        { FeatureGate g; g.applyBlockchainInfo(fixture("ycash6-testnet-fast")); }
        QCOMPARE(QSettings().value("upgrades/test-slow/Vault").toInt(), 3110000);
        QCOMPARE(QSettings().value("upgrades/test-fast/Vault").toInt(), 510400);
        FeatureGate g;
        g.restoreSaved("test", 540000);
        QCOMPARE(show(g), QString("? ? ? ? ? ?"));
    }

    // Saved by a build that kept every testnet under "test"
    void savedStateOfAnOlderBuild() {
        QSettings().setValue("upgrades/test/PQReady", 510400);
        QSettings().setValue("upgrades/test/Vault", "x");
        FeatureGate g;
        g.restoreSaved("test", 540000);
        QCOMPARE(show(g), QString("A510400 ? ? ? ? ?"));                        // all there is; what is no height is left out
        g.applyBlockchainInfo(fixture("ycash6-testnet-slow"));
        QVERIFY(!QSettings().contains("upgrades/test/PQReady"));                // and gone with the first good reply
        FeatureGate later;
        later.restoreSaved("test", 3109998);
        QCOMPARE(show(later), QString("A3090000 S3110000 N N N N"));
    }
};

QTEST_MAIN(FeatureGateTest)
#include "featuregate_test.moc"
