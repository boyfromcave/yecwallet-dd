// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

// The shared-address screens against a real regtest ycashd: a 2-of-3 address is made, funded, paid from,
// signed and sent by clicking the tab's own widgets. The node is $YCASHD, else the workspace's beta7 build
// (wt/b7-wallet-all/src/ycashd); without either the test is skipped.

#include <QtTest>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QSpinBox>
#include <QTableWidget>
#include <QTcpServer>
#include <QTemporaryDir>

#include "featuregate.h"
#include "multisig.h"
#include "multisigrpc.h"
#include "multisigtab.h"
#include "settings.h"

using json = nlohmann::json;

static QString findYcashd() {
    const QString env = qEnvironmentVariable("YCASHD");
    if (!env.isEmpty()) return QFileInfo(env).isExecutable() ? env : QString();
    for (const char* rel : { "/../b7-wallet-all/src/ycashd", "/../wt/b7-wallet-all/src/ycashd" }) {
        const QString p = QDir::cleanPath(QStringLiteral(YECWALLET_SOURCE_DIR) + rel);
        if (QFileInfo(p).isExecutable()) return p;
    }
    return QString();
}

static const int STEP = 10000;      // each button's result, in ms: an unwired button fails in seconds

static int freePort() {
    QTcpServer s;
    s.listen(QHostAddress::LocalHost, 0);
    return s.serverPort();
}

class MultisigLiveTest : public QObject {
    Q_OBJECT

    QTemporaryDir                 dir;
    QString                       ycashd;
    QProcess                      node;
    int                           rpcPort = 0;
    QNetworkAccessManager         net;
    std::unique_ptr<FeatureGate>  gate;
    std::unique_ptr<MultisigTab>  tab;
    QString                       toSave;
    QStringList                   toOpen;

    // One JSON-RPC call; the answer or its error object
    struct Answer { json result; json error; bool reached = false; };
    void post(const QString& method, const json& params, std::function<void(const Answer&)> done) {
        QNetworkRequest req(QUrl(QString("http://127.0.0.1:%1/").arg(rpcPort)));
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        req.setRawHeader("Authorization", "Basic " + QByteArray("u:p").toBase64());
        const json body = { {"jsonrpc", "1.0"}, {"id", "live"}, {"method", method.toStdString()}, {"params", params} };
        QNetworkReply* r = net.post(req, QByteArray::fromStdString(body.dump()));
        QObject::connect(r, &QNetworkReply::finished, this, [r, done]() {
            Answer a;
            const json j = json::parse(r->readAll().toStdString(), nullptr, false);
            if (j.is_object()) { a.reached = true; a.result = j.value("result", json(nullptr)); a.error = j.value("error", json(nullptr)); }
            r->deleteLater();
            done(a);
        });
    }
    Answer call(const QString& method, const json& params = json::array(), int waitMs = 300000) {
        auto state = std::make_shared<std::pair<Answer, bool>>();      // outlives a call that stops waiting
        post(method, params, [state](const Answer& a) { state->first = a; state->second = true; });
        if (!waitFor([state]() { return state->second; }, waitMs)) qWarning("no answer to %s", qPrintable(method));
        return state->first;
    }
    // QTRY_* returns void; a value-returning wrapper
    template <class F> bool waitFor(F f, int ms) {
        QElapsedTimer t; t.start();
        while (!f()) { if (t.elapsed() > ms) return false; QTest::qWait(100); }
        return true;
    }

    template <class T> T* get(const char* name) {
        T* w = tab->findChild<T*>(name);
        if (w == nullptr) qFatal("no widget %s", name);
        return w;
    }
    QPushButton* button(const char* name) { return get<QPushButton>(name); }
    QString text(const char* label) { return get<QLabel>(label)->text(); }
    void gateFromNode() {
        const Answer a = call("getblockchaininfo");
        QVERIFY(a.reached && a.error.is_null());
        QVERIFY(gate->applyBlockchainInfo(a.result));
        tab->refresh();
    }
    void mine(int n) {
        for (int i = 0; i < n; i += 10) QVERIFY(call("generate", json::array({ qMin(10, n - i) })).error.is_null());
    }

private slots:
    void initTestCase() {
        ycashd = findYcashd();
        if (ycashd.isEmpty()) {
            // Where a node is provided (the CI job that fetches one sets YECWALLET_LIVE_REQUIRED), a missing one is a failure
            if (!qEnvironmentVariableIsEmpty("YECWALLET_LIVE_REQUIRED"))
                QFAIL("YECWALLET_LIVE_REQUIRED is set but no executable ycashd: set YCASHD");
            QSKIP("no ycashd: set YCASHD, or build wt/b7-wallet-all/src/ycashd");
        }
        QVERIFY(dir.isValid());
        QCoreApplication::setOrganizationName("yecwallet-test");
        QCoreApplication::setApplicationName("multisig-live-test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.filePath("settings"));
        Settings::init();
        Settings::getInstance()->setTestnet(true);
        rpcPort = freePort();
        QFile conf(dir.filePath("ycash.conf"));
        QVERIFY(conf.open(QIODevice::WriteOnly));
        conf.write(QString("regtest=1\nrpcuser=u\nrpcpassword=p\nrpcport=%1\nport=%2\nlisten=0\n").arg(rpcPort).arg(freePort()).toLatin1());
        conf.close();
        node.start(ycashd, { "-datadir=" + dir.path(), "-nuparams=5ba81b19:1", "-nuparams=76b809bb:1", "-nuparams=50515231:5",
                             "-nuparams=6d5b7a31:30", "-pqfalconheight=10", "-pqfeaturesuseheight=20", "-pqmultisigforms",
                             "-experimentalfeatures" });
        QVERIFY(node.waitForStarted());
        QVERIFY2(waitFor([this]() { const Answer a = call("getblockcount", json::array(), 5000); return a.reached && a.error.is_null(); }, 120000),
                 "ycashd did not answer");
        mine(110);                                      // past the upgrades and coinbase maturity

        gate = std::make_unique<FeatureGate>();
        tab  = std::make_unique<MultisigTab>();
        tab->setTransport([this](const QString& method, const json& params, Multisig::Client::Ok ok, Multisig::Client::Failed failed) {
            post(method, params, [ok, failed](const Answer& a) {
                if (!a.reached) { failed("no answer", 0); return; }
                if (!a.error.is_null()) {
                    failed(QString::fromStdString(a.error.value("message", std::string())), a.error.value("code", 0));
                    return;
                }
                ok(a.result);
            });
        });
        tab->setFeatureGate(gate.get());
        tab->openFn    = [this](const QString&, const QString&) { return toOpen; };
        tab->saveFn    = [this](const QString&, const QString&, const QString&) { return toSave; };
        tab->confirmFn = [](const QString&, const QString&) { return true; };
        tab->onConnected();
        gateFromNode();
        QVERIFY(gate->isActive(FeatureGate::MULTISIG));
        QTRY_VERIFY(tab->shouldShow().value_or(false));
    }

    void cleanupTestCase() {
        tab.reset();
        if (node.state() == QProcess::Running) {
            call("stop", json::array(), 30000);
            if (!node.waitForFinished(60000)) node.kill();
        }
    }

    // Make 2 of 3 with the tab, fund it, pay from it, sign and send: every step by its button
    void createSignSend() {
        // Create: "My key", two more keys of the node, Make, Save
        button("btnMyKey")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(!get<QLineEdit>("txtMyKey")->text().isEmpty(), "My key: no key shown", STEP);
        for (int i = 0; i < 2; ++i) {
            const Answer k = call("pqmultisig_newkey");
            QVERIFY(k.error.is_null());
            get<QLineEdit>("txtKey")->setText(QString::fromStdString(k.result["address"].get<std::string>()));
            button("btnAddKey")->click();
        }
        QTRY_VERIFY2_WITH_TIMEOUT(button("btnMake")->isEnabled(), "Add key: Make stays off", STEP);
        button("btnMake")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(button("btnSaveRecord")->isEnabled(), "Make: no address made", STEP);
        toSave = dir.filePath("shared.json");
        button("btnSaveRecord")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(!get<QLineEdit>("txtAddress")->text().isEmpty(), "Save: the address is not shown", STEP);
        const QString shared = get<QLineEdit>("txtAddress")->text();
        QVERIFY(shared.startsWith("rqk"));

        // Fund it, and wait until the wallet lists the coin
        QVERIFY(call("sendtoaddress", json::array({ shared.toStdString(), 2 })).error.is_null());
        mine(1);
        QVERIFY2(waitFor([&]() {
            gateFromNode();
            for (const auto& a : tab->accounts()) if (a.record.address == shared && a.balance > 0) return true;
            return false;
        }, 60000), "the shared address was not funded");

        // Pay
        const Answer to = call("getnewaddress");
        QVERIFY(to.error.is_null());
        auto* pay = get<QTableWidget>("tblPay");
        if (pay->rowCount() == 0) button("btnAddRow")->click();
        pay->setItem(0, 0, new QTableWidgetItem(QString::fromStdString(to.result.get<std::string>())));
        pay->setItem(0, 1, new QTableWidgetItem("0.5"));
        get<QSpinBox>("spinExpiry")->setValue(1152);
        QTRY_VERIFY2_WITH_TIMEOUT(button("btnNewPayment")->isEnabled(), "Pay: New payment stays off", STEP);
        button("btnNewPayment")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(button("btnSign")->isEnabled(), "New payment: no payment to sign", STEP);
        QVERIFY(!button("btnSend")->isEnabled());
        QVERIFY2(text("lblProgress").contains("0 of 3 signed"), qPrintable(text("lblProgress")));

        // Sign: this wallet holds all three keys, so one click gives k signatures
        button("btnSign")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(text("lblProgress").contains("3 of 3 signed"), qPrintable("Sign: " + text("lblProgress")), STEP);
        QVERIFY(button("btnSend")->isEnabled());

        // Send
        button("btnSend")->click();
        QTRY_VERIFY2_WITH_TIMEOUT(text("lblReviewStatus").contains("Sent. Transaction: "), qPrintable("Send: " + text("lblReviewStatus")), STEP);
        const QString txid = text("lblReviewStatus").section("Sent. Transaction: ", 1).left(64);
        const Answer mem = call("getrawmempool");
        QVERIFY(mem.error.is_null());
        QVERIFY2(QString::fromStdString(mem.result.dump()).contains(txid), qPrintable(txid));
    }
};

QTEST_MAIN(MultisigLiveTest)
#include "multisig_live_test.moc"
