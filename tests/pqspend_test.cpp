// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

// Offline QTest for spending from a post-quantum address: a real MainWindow under
// QT_QPA_PLATFORM=offscreen against a loopback mock ycashd, with a scratch HOME.
//
// The realNode case does the same against a regtest ycashd of the caller's: set PQSPEND_CONF to its
// ycash.conf. The node must be mined to PQREADY and hold what PQSPEND_FROM, a post-quantum address of
// it, is to send; PQSPEND_DO is "send", "max", "shield" or "closed" (a send with auto-shield on, from
// the s-address PQSPEND_FROM, after the no-deposit height).

#include <QtTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "addressbook.h"
#include "connection.h"
#include "controller.h"
#include "featuregate.h"
#include "mainwindow.h"
#include "pqspend.h"
#include "settings.h"
#include "ui_mainwindow.h"

using json  = nlohmann::json;
using State = FeatureGate::State;

static const QString RQF = "rqf" + QString(50, '2'), RQS = "rqs" + QString(50, '3'), SQF = "sqf" + QString(50, '4');
static const QString SADDR = "s1" + QString(33, '3'), SAPLING = "yregtestsapling1" + QString(75, 'q'), SAPLING2 = "yregtestsapling1" + QString(75, 'p');
static const std::string TXID(64, 'c');

struct MockNode {
    QTcpServer                   server;
    QList<QPair<QString, json>>  calls;       // method, params
    QMap<QString, json>          results;     // a method that is not here is "Method not found"
    QMap<QString, QList<json>>   queued;      // taken first
    QMap<QString, QString>       refused;     // methods answered with this error
    QMap<QString, json>          txs;         // gettransaction by txid, before results
    QMap<int, QString>           failed;      // operations (from 1) that end with this error
    QList<std::function<void()>> after;       // one for each call that moves coins, before its answer
    int                          ops = 0;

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
        for (const char* m : { "z_listreceivedbyaddress", "listunspent", "z_listunspent", "getaddressesbyaccount", "listtransactions" })
            results[m] = json::array();
        results["z_listaddresses"] = json::array({ SAPLING.toStdString() });
        results["z_getmigrationstatus"] = { {"enabled", false}, {"destination_address", ""}, {"unmigrated_amount", "0.00"},
                                            {"finalized_migrated_amount", "0.00"}, {"migration_txids", json::array()} };
        results["gettransaction"] = { {"txid", TXID}, {"amount", -1.0}, {"fee", -0.000175}, {"confirmations", 0} };
        chain(200);
    }

    void chain(int blocks, int noDeposit = -1) {
        json up = { {"50515231", { {"name", "PQReady"}, {"activationheight", 5}, {"status", "active"} }} };
        json info = { {"chain", "regtest"}, {"blocks", blocks}, {"headers", blocks}, {"verificationprogress", 1.0},
                      {"upgrades", up}, {"consensus", { {"chaintip", "50515231"}, {"nextblock", "50515231"} }} };
        if (noDeposit > 0) info["saplingNoDeposit"] = { {"height", noDeposit}, {"nextblock", blocks + 1 >= noDeposit} };
        results["getblockchaininfo"] = info;
        results["getinfo"] = { {"version", 6250050}, {"blocks", blocks}, {"connections", 1}, {"testnet", false} };
    }
    void step(int n) { results["getblocktemplate"] = { {"pqcoinbase", { {"step", n}, {"step1height", 130}, {"step2height", -1} }} }; }
    void coin(const QString& addr, double amount, bool reward = false, int confirmations = 7, const std::string& txid = std::string(64, 'd')) {
        results["listunspent"].push_back({ {"txid", txid}, {"vout", 0}, {"generated", reward}, {"address", addr.toStdString()},
                                           {"amount", amount}, {"confirmations", confirmations}, {"spendable", true} });
    }
    void noCoins() { results["listunspent"] = json::array(); }
    static json merged(int left, double value) {
        return { {"remainingUTXOs", left}, {"remainingTransparentValue", value}, {"remainingNotes", 0}, {"remainingShieldedValue", 0.0}, {"mergingUTXOs", 50} };
    }
    static json shielded(int left, double value) { return { {"remainingUTXOs", left}, {"remainingValue", value}, {"shieldingUTXOs", 50} }; }

    void answer(QTcpSocket* sock, const QByteArray& body) {
        const json call = json::parse(body.toStdString());
        const QString m = QString::fromStdString(call.value("method", std::string()));
        calls << qMakePair(m, call.count("params") ? call["params"] : json());
        bool ok = true;
        json result;
        const bool moves = m == "z_sendmany" || m == "z_mergetoaddress" || m == "z_shieldcoinbase";
        if (moves && !after.isEmpty()) after.takeFirst()();
        if (refused.contains(m)) ok = false;
        else if (moves) {
            const std::string opid = "opid-" + std::to_string(++ops);
            if (m == "z_sendmany") result = !queued[m].isEmpty() ? queued[m].takeFirst() : json(opid);
            else {
                result = !queued[m].isEmpty() ? queued[m].takeFirst() : m == "z_mergetoaddress" ? merged(0, 0) : shielded(0, 0);
                if (!result.count("opid")) result["opid"] = opid;
            }
        } else if (m == "z_getoperationstatus") {
            result = json::array();
            for (int i = 1; i <= ops; i++) {
                const std::string id = "opid-" + std::to_string(i);
                if (failed.contains(i)) result.push_back({ {"id", id}, {"status", "failed"}, {"error", { {"code", -6}, {"message", failed[i].toStdString()} }} });
                else result.push_back({ {"id", id}, {"status", "success"}, {"result", { {"txid", TXID} }} });
            }
        } else if (m == "gettransaction" && txs.contains(QString::fromStdString(call["params"][0]))) {
            result = txs[QString::fromStdString(call["params"][0])];
        } else if (results.contains(m)) result = results[m];
        else ok = false;
        const json reply = ok
            ? json{ {"result", result}, {"error", nullptr}, {"id", "someid"} }
            : refused.contains(m)
            ? json{ {"result", nullptr}, {"error", { {"code", -1}, {"message", refused[m].toStdString()} }}, {"id", "someid"} }
            : json{ {"result", nullptr}, {"error", { {"code", -32601}, {"message", "Method not found"} }}, {"id", "someid"} };
        const QByteArray out = QByteArray::fromStdString(reply.dump());
        sock->write(QByteArray("HTTP/1.1 ") + (ok ? "200 OK" : "404 Not Found") +
                    "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\n\r\n" + out);
        sock->disconnectFromHost();
    }

    int count(const QString& m) const {
        int n = 0;
        for (const auto& c : calls) n += c.first == m;
        return n;
    }
    // The calls that move coins, in order: "method params"
    QStringList moves() const {
        QStringList out;
        for (const auto& c : calls)
            if (c.first == "z_sendmany" || c.first == "z_mergetoaddress" || c.first == "z_shieldcoinbase")
                out << c.first + " " + QString::fromStdString(c.second.dump());
        return out;
    }
};

class PqSpendTest : public QObject {
    Q_OBJECT

    QTemporaryDir                 home;
    std::unique_ptr<MockNode>     node;
    std::unique_ptr<MainWindow>   w;
    QTimer                        watcher;      // answers the dialogs
    QStringList                   dialogs;      // the text of each confirm dialog
    QStringList                   errors;       // the text of each message box
    QStringList                   others;       // the text of every other dialog
    QList<Qt::TextFormat>         formats;      // of each message box
    std::function<void(int)>      onDialog;     // called with the number of each confirm dialog, before it is answered
    std::function<bool(QDialog*)> onOther;      // whether to accept another dialog
    int                           accept = 99;  // how many confirm dialogs to accept; the rest are cancelled

    void answerDialog() {
        auto d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (d == nullptr) return;
        if (auto box = qobject_cast<QMessageBox*>(d)) {
            errors << box->text();
            formats << box->textFormat();
            box->accept();
            return;
        }
        QStringList text;
        for (auto l : d->findChildren<QLabel*>()) if (!l->isHidden()) text << l->text();
        if (d->objectName() != "confirm") {
            others << text.join("|");
            return onOther && onOther(d) ? d->accept() : d->reject();
        }
        dialogs << text.join("|");
        if (onDialog) onDialog(dialogs.size());
        if (accept-- > 0) d->accept();
        else d->reject();
    }

    void writeConf(const QByteArray& conf) {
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
        QTRY_VERIFY(w->isPaymentsReady());
        QTRY_VERIFY(gate().state(FeatureGate::PQREADY) == State::Active);
        QTRY_VERIFY(!w->getRPC()->getModel()->getAllZAddresses().isEmpty());
    }
    // The wallet has one window for the life of the process (hideinactive_test)
    void close() {
        if (!w) return;
        w->getRPC()->getConnection()->shutdown();
        w->hide();
        w.release();
    }

    FeatureGate& gate() { return *w->getRPC()->getFeatureGate(); }
    Ui::MainWindow* ui() { return w->ui; }
    // One forced refresh, until its balances are in
    void refresh() {
        const int before = node->count("z_listunspent");
        w->getRPC()->refresh(true);
        QTRY_VERIFY(node->count("z_listunspent") > before);
        QTest::qWait(150);
    }
    void form(const QString& from, const QString& to, const QString& amount) {
        ui()->inputsCombo->setCurrentText(from);
        QCOMPARE(ui()->inputsCombo->currentText(), from);
        ui()->Address1->setText(to);
        if (!amount.isEmpty()) ui()->Amount1->setText(amount);
    }
    void send() { ui()->sendTransactionButton->click(); }
    QStringList menu(const QString& addr) {
        QMenu m;
        w->fillBalancesMenu(m, addr);
        QStringList out;
        for (auto a : m.actions()) out << (a->isEnabled() ? "" : "(off) ") + a->text();
        return out;
    }
    void choose(const QString& addr, const QString& action) {
        auto m = new QMenu(w.get());
        w->fillBalancesMenu(*m, addr);
        for (auto a : m->actions()) if (a->text() == action) return a->trigger();
        QFAIL(qPrintable("no action " + action));
    }
    void prepare(const QString& what) {
        if (what == "Shield") return choose(RQF, SHIELD);
        form(RQF, SADDR, "1");
        if (what == "Max") ui()->Max1->setChecked(true);
        send();
    }
    QStringList receiveList() {
        QStringList out;
        for (int i = 0; i < ui()->listReceiveAddresses->count(); i++) out << ui()->listReceiveAddresses->itemText(i);
        return out;
    }
    static const inline QString SHIELD = "Shield balance to Sapling";

private slots:
    void initTestCase() {
        QVERIFY(home.isValid());
        qputenv("HOME", home.path().toUtf8());
        qputenv("YECWALLET_TEST_ISOLATE", "1");
        QCoreApplication::setOrganizationName("yecwallet-test");
        QCoreApplication::setApplicationName("pqspend_test");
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
        connect(&watcher, &QTimer::timeout, this, &PqSpendTest::answerDialog);
        watcher.start(10);
    }

    void init() {
        QSettings().clear();
        Settings::getInstance()->setAllowFetchPrices(false);
        Settings::getInstance()->setCheckForUpdates(false);
        Settings::getInstance()->setAutoShield(false);
        dialogs.clear();
        errors.clear();
        others.clear();
        formats.clear();
        onDialog = nullptr;
        onOther  = nullptr;
        accept = 99;
        node = std::make_unique<MockNode>();
    }
    void cleanup() {
        close();
        node.reset();
    }

    void addressClass() {
        for (const char* p : { "sqf", "sqs", "tqf", "tqs", "rqf", "rqs" }) {
            const QString a = p + QString(50, '2');
            QVERIFY2(Settings::isPQTAddress(a) && Settings::isValidAddress(a), p);
            QVERIFY2(!Settings::isTAddress(a), p);
            QVERIFY2(!Settings::isZAddress(a), p);
        }
        QVERIFY(Settings::isTAddress(SADDR));
    }

    void replies() {
        node->coin(RQF, 1.5);
        node->coin(RQF, 2.0, true);
        node->coin(SADDR, 9);
        node->coin(RQS, 4);
        node->results["listunspent"].back()["spendable"] = false;
        node->results["listunspent"].push_back({ {"address", 5} });
        const auto coins = PqSpend::readCoins(node->results["listunspent"]);
        QCOMPARE(coins.keys(), QStringList{ RQF });
        QCOMPARE(coins[RQF].other, 1.5);
        QCOMPARE(coins[RQF].rewards, 2.0);
        QVERIFY(PqSpend::readCoins(nullptr).isEmpty());
        node->results["listunspent"][3].erase("spendable");         // a row that does not say is not left out
        QCOMPARE(PqSpend::readCoins(node->results["listunspent"])[RQS].other, 4.0);

        QCOMPARE(PqSpend::restOf(MockNode::merged(3, 0.25)).coins, 3);
        QVERIFY(!PqSpend::restOf(MockNode::merged(3, 0.25)).moved);
        QCOMPARE(PqSpend::restOf({ {"remainingUTXOs", 0}, {"mergingTransparentValue", 1.5} }).moved.value_or(-1), 1.5);
        QCOMPARE(PqSpend::restOf({ {"remainingUTXOs", 2}, {"shieldingValue", 6.25} }).moved.value_or(-1), 6.25);
        QCOMPARE(PqSpend::restOf("opid-1").coins, 0);
        QCOMPARE(PqSpend::restOf({ {"remainingUTXOs", 1e12} }).coins, std::numeric_limits<int>::max());     // no int holds it
        QCOMPARE(PqSpend::restOf({ {"remainingUTXOs", -1e12} }).coins, 0);
        QCOMPARE(PqSpend::opidOf("opid-1"), QString("opid-1"));
        QCOMPARE(PqSpend::opidOf({ {"opid", "opid-2"} }), QString("opid-2"));
        QCOMPARE(*PqSpend::feeOf({ {"fee", -0.000175} }), 0.000175);
        QCOMPARE(*PqSpend::feeOf({ {"fee", 0.02} }), 0.02);
        QVERIFY(!PqSpend::feeOf({ {"amount", -1} }));
    }

    // An amount: z_sendmany with a null fee, the change left to the address, though auto-shield is on
    void sendAnAmount_data() {
        QTest::addColumn<QString>("from");
        QTest::newRow("Falcon, regtest") << RQF;
        QTest::newRow("SLH-DSA, regtest") << RQS;
        QTest::newRow("Falcon, mainnet prefix") << SQF;
    }
    void sendAnAmount() {
        QFETCH(QString, from);
        Settings::getInstance()->setAutoShield(true);
        Settings::getInstance()->setAllowCustomFees(true);
        node->coin(from, 5);
        node->coin(SADDR, 3);
        open();
        form(from, SADDR, "1.25");
        QCOMPARE(ui()->minerFeeAmt->text(), QString());
        QCOMPARE(ui()->minerFeeAmt->placeholderText(), QString("Set by node"));
        QVERIFY(ui()->minerFeeAmt->isReadOnly());
        send();
        QCOMPARE(dialogs.size(), 1);
        QVERIFY2(dialogs[0].contains("Set by node"), qPrintable(dialogs[0]));
        QVERIFY2(dialogs[0].contains(from.left(8) + " " + from.mid(8, 8) + " "), qPrintable(dialogs[0]));     // in groups of 8
        QTRY_COMPARE(node->moves(), QStringList{ "z_sendmany " + QString::fromStdString(json::array({ from.toStdString(),
                     json::array({ { {"address", SADDR.toStdString()}, {"amount", "1.25"} } }), 1, nullptr }).dump()) });
        // The fee that the node took, and the txid still to be copied
        QTRY_VERIFY2(ui()->statusBar->currentMessage().endsWith("(fee 0.000175 YEC)"), qPrintable(ui()->statusBar->currentMessage()));
        QTimer::singleShot(50, this, []() {
            auto m = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (m == nullptr) return;
            for (auto a : m->actions()) if (a->text() == "Copy txid") a->trigger();
            m->close();
        });
        emit ui()->statusBar->customContextMenuRequested(QPoint(1, 1));
        QCOMPARE(QGuiApplication::clipboard()->text(), QString::fromStdString(TXID));

        // From an s-address the wallet's own fee is there again, and the change is shielded
        form(SADDR, SADDR, "1");
        QCOMPARE(ui()->minerFeeAmt->text(), QString("0.00001"));
        QVERIFY(!ui()->minerFeeAmt->isReadOnly());
        node->calls.clear();
        send();
        QTRY_COMPARE(node->moves().size(), 1);
        QVERIFY2(node->moves()[0].contains(SAPLING) && !node->moves()[0].endsWith("null]"), qPrintable(node->moves()[0]));
        // and its fee was in the dialog, so it is not asked for
        QTRY_VERIFY(ui()->statusBar->currentMessage().contains(QString::fromStdString(TXID)));
        QTest::qWait(150);
        QVERIFY2(!ui()->statusBar->currentMessage().contains("(fee"), qPrintable(ui()->statusBar->currentMessage()));
    }

    // A refresh rebuilds the from list; it does not touch a fee that the user typed
    void refreshKeepsATypedFee() {
        Settings::getInstance()->setAllowCustomFees(true);
        node->coin(RQF, 5);
        node->coin(SADDR, 3);
        open();
        form(SADDR, SADDR, "1");
        ui()->minerFeeAmt->setText("0.0005");
        refresh();
        QCOMPARE(ui()->inputsCombo->currentText(), SADDR);
        QCOMPARE(ui()->minerFeeAmt->text(), QString("0.0005"));
    }

    // Max: z_mergetoaddress, asked again for what did not fit
    void max() {
        Settings::getInstance()->setAutoShield(true);
        node->coin(RQF, 5);
        node->coin(RQF, 6.25, true);
        node->coin(SADDR, 3);
        node->queued["z_mergetoaddress"] << MockNode::merged(7, 0.75) << MockNode::merged(0, 0);
        node->after << [this]() { node->noCoins(); node->coin(RQF, 0.75); };
        open();
        form(RQF, SADDR, "");
        ui()->Max1->setChecked(true);
        QCOMPARE(ui()->Amount1->text(), QString("5"));                          // without the mining rewards
        send();
        const QString call = QString("z_mergetoaddress [[\"%1\"],\"%2\",null]").arg(RQF, SADDR);
        QTRY_COMPARE(node->moves(), QStringList({ call, call }));
        QTRY_COMPARE(dialogs.size(), 2);
        QVERIFY2(dialogs[0].contains("All coins of this address, less the fee set by the node"), qPrintable(dialogs[0]));
        QVERIFY2(dialogs[0].contains("mining rewards (6.25 YEC) are not part"), qPrintable(dialogs[0]));
        QVERIFY2(dialogs[0].contains("|5 YEC|") && dialogs[1].contains("|0.75 YEC|"), qPrintable(dialogs[1]));
        QTest::qWait(150);
        QCOMPARE(dialogs.size(), 2);
        QVERIFY(errors.isEmpty());
    }

    void maxStopsWhenCancelled() {
        node->coin(RQF, 5);
        node->queued["z_mergetoaddress"] << MockNode::merged(7, 0.75) << MockNode::merged(7, 0.75);
        open();
        form(RQF, SADDR, "");
        ui()->Max1->setChecked(true);
        accept = 1;
        send();
        QTRY_COMPARE(dialogs.size(), 2);
        QTest::qWait(150);
        QCOMPARE(node->moves().size(), 1);
    }

    void maxWithMemo() {
        node->coin(RQF, 5);
        open();
        form(RQF, SAPLING, "");
        ui()->Max1->setChecked(true);
        ui()->MemoTxt1->setText("hi");
        send();
        QTRY_COMPARE(node->moves(), QStringList{ QString("z_mergetoaddress [[\"%1\"],\"%2\",null,null,null,\"6869\"]").arg(RQF, SAPLING) });
    }

    // Max follows the from address
    void maxFollowsTheSource() {
        node->coin(RQF, 5);
        node->coin(SADDR, 3);
        open();
        form(SADDR, SADDR, "");
        ui()->Max1->setChecked(true);
        QCOMPARE(ui()->Amount1->text(), QString("2.99999"));
        ui()->inputsCombo->setCurrentText(RQF);
        QCOMPARE(ui()->Amount1->text(), QString("5"));
        ui()->inputsCombo->setCurrentText(SADDR);
        QCOMPARE(ui()->Amount1->text(), QString("2.99999"));
    }

    void maxRefusals() {
        node->coin(RQF, 5);
        node->coin(RQS, 6.25, true);
        open();
        form(RQF, SADDR, "");
        ui()->Max1->setChecked(true);
        ui()->addAddressButton->click();
        ui()->sendToWidgets->findChild<QLineEdit*>("Address2")->setText(SAPLING);
        ui()->sendToWidgets->findChild<QLineEdit*>("Amount2")->setText("1");
        send();
        QCOMPARE(errors.size(), 1);
        QVERIFY2(errors[0].contains("pays one recipient only"), qPrintable(errors[0]));

        ui()->cancelSendButton->click();
        form(RQS, SADDR, "");
        ui()->Max1->setChecked(true);
        send();
        QCOMPARE(errors.size(), 2);
        QVERIFY2(errors[1].contains("are mining rewards"), qPrintable(errors[1]));
        QVERIFY(dialogs.isEmpty());
        QVERIFY(node->moves().isEmpty());

        Tx tx;
        tx.fromAddr = RQF;
        tx.call = Tx::Merge;
        tx.toAddrs << ToFields{ "yqrf1" + QString(60, 'q'), 5, "", "" };
        QVERIFY(PqSpend::refusal(tx, { 0, 5 }).contains("cannot pay a Yugen address"));
        tx.toAddrs[0].addr = SADDR;
        QVERIFY(PqSpend::refusal(tx, {}).contains("no coins"));
        QCOMPARE(PqSpend::refusal(tx, { 0, 5 }), QString());

        // Mining rewards alone: only a way that is open is named
        const PqSpend::Coins rewards{ 6, 0 };
        auto text = [&](std::optional<int> step, bool closed, bool haveSapling) {
            return PqSpend::refusal(tx, rewards, PqSpend::actions(rewards, step, closed, haveSapling));
        };
        QVERIFY(text(1, false, true).endsWith("Shield them from the Balance tab, or type the amount."));
        QVERIFY(text(0, false, true).endsWith("Shield them from the Balance tab."));
        QVERIFY(text(1, true, true).endsWith("Type the amount instead."));
        QVERIFY(text(0, false, false).endsWith("make a y-address first."));
        QVERIFY(PqSpend::refusal(tx, { 0, 0, 7 }).contains("7 YEC is not confirmed"));
    }

    // Any node may refuse a call: its words are shown as they are, no step follows and nothing is watched
    void refusedByTheNode_data() {
        QTest::addColumn<QString>("what");
        QTest::addColumn<QString>("method");
        QTest::newRow("Send") << "Send" << "z_sendmany";
        QTest::newRow("Max") << "Max" << "z_mergetoaddress";
        QTest::newRow("Shield") << "Shield" << "z_shieldcoinbase";
    }
    void refusedByTheNode() {
        QFETCH(QString, what);
        QFETCH(QString, method);
        const QString text = "JSON value is not a number as expected <b>1</b>";
        node->coin(RQF, 6.25, true);
        node->coin(RQF, 5);
        node->refused[method] = text;
        open();
        prepare(what);
        QTRY_COMPARE(errors, QStringList{ text });
        QCOMPARE(formats[0], Qt::PlainText);
        const int asked = node->count("z_getoperationstatus");
        QTest::qWait(300);
        QCOMPARE(dialogs.size(), 1);
        QCOMPARE(errors.size(), 1);
        QCOMPARE(node->moves().size(), 1);
        QVERIFY(node->moves()[0].startsWith(method));
        QCOMPARE(node->count("z_getoperationstatus"), asked);
        QVERIFY(!w->loadingLabel->isVisible());
        QCOMPARE(ui()->statusBar->currentMessage(), QString("The transaction failed"));

        // The same again, on a node that takes it
        node->refused.clear();
        prepare(what);
        QTRY_VERIFY(ui()->statusBar->currentMessage().contains(QString::fromStdString(TXID)));
        QCOMPARE(errors.size(), 1);
    }

    // An operation that fails after the call: no later step, though coins remain
    void noStepAfterAFailedOne() {
        node->coin(RQF, 6.25, true);
        node->coin(RQF, 5);
        node->queued["z_shieldcoinbase"] << MockNode::shielded(2, 1.25);
        node->failed[1] = "the operation failed";
        open();
        choose(RQF, SHIELD);
        QTRY_COMPARE(errors.size(), 1);
        QVERIFY2(errors[0].contains("opid-1") && errors[0].contains("the operation failed"), qPrintable(errors[0]));
        QTest::qWait(300);
        QCOMPARE(dialogs.size(), 1);
        QCOMPARE(node->moves().size(), 1);
    }

    // Rewards that do not pay their own fee do not keep the other coins from being shielded
    void rewardsBelowTheirFee() {
        node->coin(RQF, 0.001, true);
        node->coin(RQF, 5);
        node->refused["z_shieldcoinbase"] = "Insufficient coinbase funds, have 0.001, which is less than miners fee 0.018";
        open();
        choose(RQF, SHIELD);
        QTRY_COMPARE(node->moves().size(), 2);
        QCOMPARE(errors, QStringList{ node->refused["z_shieldcoinbase"] });
        QCOMPARE(dialogs.size(), 2);
        QVERIFY2(dialogs[1].contains("|5 YEC|"), qPrintable(dialogs[1]));
        QVERIFY(node->moves()[1].startsWith("z_mergetoaddress"));
    }

    // Each step is asked with the balance of that moment
    void secondStepReadsTheBalance() {
        node->coin(RQF, 6.25, true);
        node->coin(RQF, 5);
        node->after << [this]() { node->noCoins(); node->coin(RQF, 5); node->coin(RQF, 100); };
        open();
        choose(RQF, SHIELD);
        QTRY_COMPARE(dialogs.size(), 2);
        QVERIFY2(dialogs[1].contains("|105 YEC|"), qPrintable(dialogs[1]));
        QTRY_COMPARE(node->moves().size(), 2);
        QCOMPARE(dialogs.size(), 2);
    }

    // The amount changed while the dialog was open: no call, and asked again
    void amountChangesUnderTheDialog_data() {
        QTest::addColumn<QString>("what");
        QTest::newRow("Max") << "Max";
        QTest::newRow("Shield") << "Shield";
    }
    void amountChangesUnderTheDialog() {
        QFETCH(QString, what);
        const bool rewards = what == "Shield";
        node->coin(RQF, 5, rewards);
        open();
        int movesAtSecond = -1;
        onDialog = [&](int n) {
            if (n == 1) node->coin(RQF, 2, rewards);
            if (n == 2) movesAtSecond = node->moves().size();
        };
        prepare(what);
        QTRY_COMPARE(node->moves().size(), 1);
        QCOMPARE(movesAtSecond, 0);
        QCOMPARE(dialogs.size(), 2);
        QVERIFY2(dialogs[0].contains("|5 YEC|") && dialogs[1].contains("|7 YEC|"), qPrintable(dialogs[1]));
        QVERIFY2(dialogs[1].contains("so the 5 YEC you confirmed was not sent"), qPrintable(dialogs[1]));
        QVERIFY(!dialogs[0].contains("was not sent"));

        // Cancelled at the second dialog: nothing is sent
        node->calls.clear();
        dialogs.clear();
        accept = 1;
        prepare(what);
        QTRY_COMPARE(dialogs.size(), 2);
        QTest::qWait(200);
        QVERIFY(node->moves().isEmpty());

        // Nothing is left: said, and nothing is sent
        dialogs.clear();
        accept = 99;
        onDialog = [&](int) { node->noCoins(); };
        prepare(what);
        QTRY_COMPARE(errors, QStringList{ "This address has no coins to send." });
        QTest::qWait(200);
        QCOMPARE(dialogs.size(), 1);
        QCOMPARE(errors.size(), 1);
        QVERIFY(node->moves().isEmpty());
    }

    void balanceCannotBeRead() {
        node->coin(RQF, 5);
        open();
        onDialog = [&](int) { node->refused["listunspent"] = "wallet busy"; };
        prepare("Max");
        QTRY_COMPARE(errors.size(), 1);
        QVERIFY2(errors[0].contains("this step was not sent") && errors[0].endsWith("wallet busy"), qPrintable(errors[0]));
        QTest::qWait(200);
        QVERIFY(node->moves().isEmpty());
        node->refused.clear();

        QStringList said;
        ZcashdRPC none;
        none.sendZTransaction(json::array(), [](json) {}, [&](QString e) { said << e; });
        none.fetchTransparentUnspent([](json, QSet<QString>) {}, [&](QString e) { said << e; });
        QCOMPARE(said, QStringList({ "No Connection", "No Connection" }));
    }

    // Two clicks before the balance is there are one Max
    void clickedTwice() {
        node->coin(RQF, 5);
        open();
        form(RQF, SADDR, "");
        ui()->Max1->setChecked(true);
        send();
        send();
        QTRY_COMPARE(node->moves().size(), 1);
        QTest::qWait(300);
        QCOMPARE(dialogs.size(), 1);
        QCOMPARE(node->moves().size(), 1);
    }

    // The node moves its own unconfirmed change, and leaves what others have sent until it is confirmed
    void unconfirmedCoins() {
        const std::string change(64, 'a'), incoming(64, 'b');
        node->coin(RQF, 1);
        node->coin(RQF, 2, false, 0, change);
        node->coin(RQF, 100, false, 0, incoming);
        node->txs[QString::fromStdString(change)]   = { {"txid", change}, {"fee", -0.0001} };
        node->txs[QString::fromStdString(incoming)] = { {"txid", incoming}, {"amount", 100} };
        json answer = MockNode::merged(0, 0);
        answer["mergingTransparentValue"] = 2.75;
        node->queued["z_mergetoaddress"] << answer;
        open();
        form(RQF, SADDR, "");
        ui()->Max1->setChecked(true);
        QCOMPARE(ui()->Amount1->text(), QString("3"));
        send();
        QTRY_COMPARE(node->moves().size(), 1);
        QVERIFY2(dialogs[0].contains("|3 YEC|") && dialogs[0].contains("100 YEC is not confirmed yet and stays"), qPrintable(dialogs[0]));
        QVERIFY2(dialogs[0].contains("leaves out a coin that is worth less than the fee it adds"), qPrintable(dialogs[0]));
        // What the node says it moved
        QTRY_VERIFY2(ui()->statusBar->currentMessage().endsWith("(2.75 YEC moved) (fee 0.000175 YEC)"), qPrintable(ui()->statusBar->currentMessage()));
    }

    // One call takes 50 coins: the dialog shows those, not the sum of all
    void moreCoinsThanOneCallTakes() {
        for (int i = 0; i < 60; i++) node->coin(RQF, i < 50 ? 0.1 : 0.2);
        for (int i = 0; i < 60; i++) node->coin(RQS, i < 50 ? 1 : 3, true);
        const auto coins = PqSpend::readCoins(node->results["listunspent"]);
        QCOMPARE(Settings::getDecimalString(coins[RQF].other), QString("7"));
        QCOMPARE(Settings::getDecimalString(coins[RQF].otherNext), QString("5"));       // in the node's order
        QCOMPARE(coins[RQS].rewards, 80.0);
        QCOMPARE(coins[RQS].rewardsNext, 70.0);                                         // the largest first
        accept = 0;
        open();
        prepare("Max");
        QTRY_COMPARE(dialogs.size(), 1);
        QVERIFY2(dialogs[0].contains("|5 YEC|") && dialogs[0].contains("50 coins of this address") && dialogs[0].contains("the rest (2 YEC)"), qPrintable(dialogs[0]));
        choose(RQS, SHIELD);
        QTRY_COMPARE(dialogs.size(), 2);
        QVERIFY2(dialogs[1].contains("|70 YEC|") && dialogs[1].contains("50 largest mining rewards") && dialogs[1].contains("the rest (10 YEC)"), qPrintable(dialogs[1]));
        QVERIFY(node->moves().isEmpty());
    }

    // An answer that does not say how much is left
    void repeatWithoutAValue() {
        node->coin(RQF, 5);
        node->queued["z_mergetoaddress"] << json{ {"remainingUTXOs", 7} };
        node->after << [this]() { node->noCoins(); node->coin(RQF, 0.5); };
        open();
        prepare("Max");
        QTRY_COMPARE(dialogs.size(), 2);
        QVERIFY2(dialogs[1].contains("|0.5 YEC|"), qPrintable(dialogs[1]));
    }

    void answerWithoutAnOperation_data() { refusedByTheNode_data(); }
    void answerWithoutAnOperation() {
        QFETCH(QString, what);
        QFETCH(QString, method);
        node->coin(RQF, 6.25, true);
        node->coin(RQF, 5);
        node->queued[method] << (what == "Send" ? json(nullptr) : json{ {"remainingUTXOs", 3}, {"opid", nullptr} });
        open();
        prepare(what);
        QTRY_COMPARE(errors.size(), 1);
        QVERIFY2(errors[0].contains("names no operation"), qPrintable(errors[0]));
        QTest::qWait(300);
        QCOMPARE(dialogs.size(), 1);
        QVERIFY(!w->loadingLabel->isVisible());
        QVERIFY(!ui()->statusBar->currentMessage().contains("Computing"));
    }

    // The fee is that of the transaction just sent, and it does not replace a newer message
    void feeOfTheTransactionSent() {
        node->coin(RQF, 5);
        node->txs[QString::fromStdString(TXID)] = { {"txid", TXID}, {"fee", -0.0123} };
        open();
        prepare("Send");
        QTRY_VERIFY2(ui()->statusBar->currentMessage().endsWith("(fee 0.0123 YEC)"), qPrintable(ui()->statusBar->currentMessage()));

        Tx tx;
        tx.fromAddr = RQF;
        const int before = node->count("gettransaction");
        w->getRPC()->showSent(tx, QString::fromStdString(TXID));
        ui()->statusBar->showMessage("Computing Tx: opid-9");
        QTRY_COMPARE(node->count("gettransaction"), before + 1);
        QTest::qWait(150);
        QCOMPARE(ui()->statusBar->currentMessage(), QString("Computing Tx: opid-9"));
    }

    // Max from an ordinary address is an amount, and a refresh updates the one of a post-quantum address
    void maxAmounts() {
        node->coin(RQF, 5);
        node->coin(SADDR, 3);
        open();
        form(RQF, SADDR, "");
        ui()->Max1->setChecked(true);
        node->coin(RQF, 2);
        refresh();
        QTRY_COMPARE(ui()->Amount1->text(), QString("7"));

        form(SADDR, SADDR, "");
        send();
        QTRY_COMPARE(node->moves().size(), 1);
        QVERIFY2(node->moves()[0].startsWith("z_sendmany") && node->moves()[0].contains("\"2.99999\""), qPrintable(node->moves()[0]));

        // A memo has no place in a payment to a transparent address
        Tx tx;
        tx.fromAddr = RQF;
        tx.call = Tx::Merge;
        tx.toAddrs << ToFields{ SADDR, 5, "hi", "6869" };
        QCOMPARE(PqSpend::params(tx).size(), size_t(3));
    }

    // The from address with Max is gone: the next one in the list does not get its Max
    void maxOfAnAddressThatIsGone() {
        node->coin(RQF, 5);
        node->coin(RQS, 40);
        open();
        form(RQF, SADDR, "");
        ui()->Max1->setChecked(true);
        node->noCoins();
        node->coin(RQS, 40);
        refresh();
        QTRY_COMPARE(ui()->inputsCombo->currentText(), RQS);
        QVERIFY(!ui()->Max1->isChecked());
        QCOMPARE(ui()->Amount1->text(), QString());
        QVERIFY(!ui()->Amount1->isReadOnly());
    }

    // Coins, addresses and step are those of the connected node
    void forgottenWithTheConnection() {
        node->step(1);
        node->coin(RQS, 6.25, true);
        node->results["getaddressesbyaccount"] = json::array({ RQF.toStdString() });
        auto rpc = [this]() { return w->getRPC(); };
        auto known = [&]() { return !rpc()->getPQCoins().isEmpty() && !rpc()->getAllPQAddresses().isEmpty() && rpc()->getCoinbaseStep() == 1; };
        auto none  = [&]() { return rpc()->getPQCoins().isEmpty() && rpc()->getAllPQAddresses().isEmpty() && !rpc()->getCoinbaseStep(); };
        open();
        QTRY_VERIFY(known());
        rpc()->noConnection();
        QVERIFY(none());
        refresh();
        QTRY_VERIFY(known());
        auto old  = rpc()->getConnection();                 // another node is connected
        auto next = new Connection(w.get(), new QNetworkAccessManager(w.get()), new QNetworkRequest(*old->request), old->config);
        next->nodeVersion = old->nodeVersion;
        rpc()->setConnection(next);
        QVERIFY(none());
        QTRY_VERIFY(known());
    }

    // The form is emptied by the first call only
    void formIsClearedOnce() {
        node->coin(RQF, 5);
        node->coin(RQS, 6, true);
        node->queued["z_mergetoaddress"] << MockNode::merged(7, 0.75);
        open();
        onDialog = [&](int n) { if (n == 2) form(RQF, SAPLING, "0.5"); };       // typed before the second call
        prepare("Max");
        QTRY_COMPARE(node->moves().size(), 2);
        QTest::qWait(200);
        QCOMPARE(dialogs.size(), 2);
        QCOMPARE(ui()->Address1->text(), SAPLING);
        QCOMPARE(ui()->Amount1->text(), QString("0.5"));

        // Shield of a row leaves it too
        choose(RQS, SHIELD);
        QTRY_COMPARE(node->count("z_shieldcoinbase"), 1);
        QCOMPARE(ui()->Address1->text(), SAPLING);

        send();
        QTRY_COMPARE(node->count("z_sendmany"), 1);
        QCOMPARE(ui()->Address1->text(), QString());
        QCOMPARE(ui()->Amount1->text(), QString());
    }

    // The fee field: the user's only with custom fees on, never from a post-quantum address
    void feeField() {
        node->coin(RQF, 5);
        node->coin(SADDR, 3);
        open();
        ui()->inputsCombo->setCurrentText(RQF);
        ui()->inputsCombo->setCurrentText(SADDR);
        QCOMPARE(ui()->minerFeeAmt->text(), QString("0.00001"));
        QVERIFY(ui()->minerFeeAmt->isReadOnly());

        bool custom = true;
        onOther = [&](QDialog* d) {
            auto box = d->findChild<QCheckBox*>("chkCustomFees");
            if (box) box->setChecked(custom);
            return box != nullptr;
        };
        ui()->actionSettings->trigger();
        QCOMPARE(others.size(), 1);
        QVERIFY(!ui()->minerFeeAmt->isReadOnly());
        ui()->inputsCombo->setCurrentText(RQF);
        ui()->actionSettings->trigger();
        QCOMPARE(others.size(), 2);
        QCOMPARE(ui()->minerFeeAmt->text(), QString());
        QCOMPARE(ui()->minerFeeAmt->placeholderText(), QString("Set by node"));
        QVERIFY(ui()->minerFeeAmt->isReadOnly());
        custom = false;
        ui()->inputsCombo->setCurrentText(SADDR);
        ui()->actionSettings->trigger();
        QVERIFY(ui()->minerFeeAmt->isReadOnly());
    }

    // The list was empty for a while, and Cancel put the wallet's own fee into the field
    void feeFieldAfterAnEmptyList() {
        node->coin(RQF, 5);
        open();
        QTRY_COMPARE(ui()->minerFeeAmt->text(), QString());
        node->noCoins();
        refresh();
        QTRY_COMPARE(ui()->inputsCombo->count(), 0);
        ui()->cancelSendButton->click();
        QCOMPARE(ui()->minerFeeAmt->text(), QString("0.00001"));
        node->coin(RQF, 5);
        refresh();
        QTRY_COMPARE(ui()->inputsCombo->currentText(), RQF);
        QCOMPARE(ui()->minerFeeAmt->text(), QString());
        QCOMPARE(ui()->minerFeeAmt->placeholderText(), QString("Set by node"));
    }

    // The mining rewards, until none is left, then the other coins; each call confirmed by itself
    void shield() {
        node->coin(RQF, 6.25, true);
        node->coin(RQF, 5);
        node->queued["z_shieldcoinbase"] << MockNode::shielded(2, 1.25) << MockNode::shielded(0, 0);
        node->after << [this]() { node->noCoins(); node->coin(RQF, 1.25, true); node->coin(RQF, 5); }
                    << [this]() { node->noCoins(); node->coin(RQF, 5); };
        open();
        QVERIFY(menu(RQF).contains(SHIELD));
        choose(RQF, SHIELD);
        const QString rewards = QString("z_shieldcoinbase [\"%1\",\"%2\",null]").arg(RQF, SAPLING);
        QTRY_COMPARE(node->moves(), QStringList({ rewards, rewards, QString("z_mergetoaddress [[\"%1\"],\"%2\",null]").arg(RQF, SAPLING) }));
        QTRY_COMPARE(dialogs.size(), 3);
        QVERIFY2(dialogs[0].contains("|6.25 YEC|") && dialogs[0].contains("All mining rewards of this address, less the fee"), qPrintable(dialogs[0]));
        QVERIFY2(dialogs[1].contains("|1.25 YEC|"), qPrintable(dialogs[1]));
        QVERIFY2(dialogs[2].contains("|5 YEC|") && dialogs[2].contains("All coins of this address"), qPrintable(dialogs[2]));
        for (const QString& d : dialogs) QVERIFY(d.contains("Set by node"));
    }

    // What a row of the Balance tab offers
    void balanceRow() {
        node->coin(RQF, 5);
        node->coin(RQS, 6.25, true);
        node->coin(SADDR, 3);
        open();
        const QString sendRqs = "Send from " + RQS.left(40) + "...", sendRqf = "Send from " + RQF.left(40) + "...";
        QVERIFY(menu(RQF).contains(sendRqf) && menu(RQF).contains(SHIELD));
        QVERIFY(!menu(RQF).contains("Get private key"));
        QVERIFY(menu(SADDR).contains(SHIELD) && menu(SADDR).contains("Get private key"));
        QVERIFY2(menu(RQS).contains(sendRqs), "the step is not known: the node decides");

        node->step(0);
        refresh();
        QTRY_VERIFY(w->getRPC()->getCoinbaseStep() == 0);
        QVERIFY(!menu(RQS).contains(sendRqs) && menu(RQS).contains(SHIELD));
        QVERIFY2(menu(RQS).join("|").contains("(off) These coins are mining rewards"), qPrintable(menu(RQS).join("|")));
        QVERIFY(menu(RQF).contains(sendRqf));

        // A double-click says the same, and opens the Send tab where a send is possible
        auto row = [&](const QString& a) {
            for (int i = 0; i < ui()->balancesTable->model()->rowCount(); i++)
                if (ui()->balancesTable->model()->index(i, 0).data().toString() == a) return ui()->balancesTable->model()->index(i, 0);
            return QModelIndex();
        };
        ui()->tabWidget->setCurrentIndex(0);
        emit ui()->balancesTable->doubleClicked(row(RQS));
        QCOMPARE(ui()->tabWidget->currentIndex(), 0);
        QVERIFY(ui()->statusBar->currentMessage().contains("mining rewards"));
        emit ui()->balancesTable->doubleClicked(row(RQF));
        QCOMPARE(ui()->tabWidget->currentIndex(), 1);
        QCOMPARE(ui()->inputsCombo->currentText(), RQF);

        node->step(1);
        refresh();
        QTRY_VERIFY(w->getRPC()->getCoinbaseStep() == 1);
        QVERIFY(menu(RQS).contains(sendRqs) && menu(RQS).contains(SHIELD));

        // The rule does not go back: not asked again
        const int asked = node->count("getblocktemplate");
        refresh();
        QCOMPARE(node->count("getblocktemplate"), asked);

        // Without a y-address there is nowhere to shield to
        node->results["z_listaddresses"] = json::array();
        refresh();
        QTRY_VERIFY(w->getRPC()->getDefaultSaplingAddress().isEmpty());
        for (const QString& a : { RQS, RQF }) {
            QVERIFY(!menu(a).contains(SHIELD));
            QVERIFY2(menu(a).contains("(off) To shield, make a y-address first"), qPrintable(menu(a).join("|")));
        }
    }

    void rowActions() {
        // Before step 1 an address that has other coins too can send those
        QVERIFY(PqSpend::actions({ 6, 5 }, 0, false, true).send);
        QVERIFY(!PqSpend::actions({ 6, 0 }, 0, false, true).send);
        // Once Sapling is closed, rewards need no shielding
        const auto closed = PqSpend::actions({ 6, 0 }, 0, true, true);
        QVERIFY(closed.send && !closed.shield && closed.reason.isEmpty());
        QVERIFY(PqSpend::actions({ 0, 0, 5 }, 1, false, true).reason.contains("not confirmed yet"));
    }

    // The node stops answering: an old step 0 does not go on hiding Send
    void stepNoLongerAnswered() {
        node->step(0);
        node->coin(RQS, 6.25, true);
        open();
        const QString sendRqs = "Send from " + RQS.left(40) + "...";
        QTRY_VERIFY(w->getRPC()->getCoinbaseStep() == 0);
        QVERIFY(!menu(RQS).contains(sendRqs));
        node->refused["getblocktemplate"] = "Ycash is not connected!";
        refresh();
        QTRY_VERIFY(!w->getRPC()->getCoinbaseStep());
        QVERIFY(menu(RQS).contains(sendRqs));
        QVERIFY(errors.isEmpty());

        node->refused.clear();
        node->step(0);
        refresh();
        QTRY_VERIFY(w->getRPC()->getCoinbaseStep() == 0);
        node->results["getblocktemplate"]["pqcoinbase"]["step"] = 1e12;      // not a step
        refresh();
        QTRY_VERIFY(!w->getRPC()->getCoinbaseStep());
    }

    // A row whose coins this wallet cannot spend offers no Shield, and says so
    void rowWithoutSpendableCoins() {
        node->coin(RQF, 5);
        node->results["listunspent"].back()["spendable"] = false;
        open();
        QVERIFY(!menu(RQF).contains(SHIELD));
        QVERIFY2(menu(RQF).join("|").contains("(off) This wallet cannot spend the coins"), qPrintable(menu(RQF).join("|")));

        // Spent since the last refresh: a click is answered
        node->noCoins();
        node->coin(RQF, 5);
        refresh();
        QTRY_VERIFY(menu(RQF).contains(SHIELD));
        node->noCoins();
        choose(RQF, SHIELD);
        QTRY_COMPARE(errors, QStringList{ "This address has no coins to send." });
        QVERIFY(dialogs.isEmpty() && node->moves().isEmpty());
    }

    // Asked for only where the answer decides something
    void coinbaseStepIsNotAskedForNothing() {
        node->step(0);
        node->coin(RQF, 5);
        node->coin(RQF, 6.25, true);
        open();
        refresh();
        QCOMPARE(node->count("getblocktemplate"), 0);
    }

    // Sapling takes no more deposits: no Shield, transparent change, and one word about it
    void saplingClosed() {
        Settings::getInstance()->setAutoShield(true);
        node->chain(198, 200);
        node->coin(RQF, 5);
        node->coin(SADDR, 3);
        open();
        QVERIFY(menu(RQF).contains(SHIELD) && menu(SADDR).contains(SHIELD));

        node->chain(199, 200);          // the next block is under the rule
        refresh();
        QTRY_VERIFY(w->getRPC()->isSaplingClosed());
        QVERIFY(!menu(RQF).contains(SHIELD) && !menu(SADDR).contains(SHIELD));
        for (int i = 0; i < 2; i++) {
            form(SADDR, SADDR, "1");
            send();
            QTRY_COMPARE(node->moves().size(), i + 1);
            QVERIFY2(!node->moves()[i].contains(SAPLING), qPrintable(node->moves()[i]));
        }
        QCOMPARE(dialogs.size(), 2);
        QVERIFY2(dialogs[0].contains("Sapling takes no more deposits on this network: the change stays transparent"), qPrintable(dialogs[0]));
        QVERIFY2(!dialogs[1].contains("Sapling takes no more deposits"), qPrintable(dialogs[1]));

        // Once for each network
        const QString network = gate().network();
        node->results["getblockchaininfo"]["chain"] = "test";
        refresh();
        QTRY_VERIFY(gate().network() != network && w->getRPC()->isSaplingClosed());
        form(SADDR, SADDR, "1");
        send();
        QTRY_COMPARE(dialogs.size(), 3);
        QVERIFY2(dialogs[2].contains("Sapling takes no more deposits"), qPrintable(dialogs[2]));
    }

    // Receive tab: the post-quantum addresses have their own type
    void receive() {
        const QString residual = "rqs" + QString(50, '7');
        node->coin(residual, 2);
        node->results["getaddressesbyaccount"] = json::array({ SADDR.toStdString(), SQF.toStdString(), RQF.toStdString() });
        node->results["getnewaddress"] = RQS.toStdString();
        open();
        ui()->tabWidget->setCurrentIndex(2);
        QTRY_VERIFY(ui()->rdioPQAddr->isVisible());
        QTRY_COMPARE(w->getRPC()->getModel()->getAllTAddresses(), QList<QString>{ SADDR });
        ui()->rdioTAddr->setChecked(true);
        QCOMPARE(receiveList(), QStringList{ SADDR });
        QVERIFY(ui()->exportKey->isVisible());

        ui()->rdioPQAddr->setChecked(true);
        QCOMPARE(receiveList(), QStringList({ residual, SQF, RQF }));
        QVERIFY(ui()->cmbPQScheme->isVisible());
        QVERIFY(!ui()->exportKey->isVisible() && !ui()->exportViewKey->isVisible() && !ui()->pb_export_ivk->isVisible());
        QCOMPARE(ui()->cmbPQScheme->itemText(1), QString("SLH-DSA (larger, hash-based)"));
        w->updateLabels();
        QCOMPARE(receiveList(), QStringList({ residual, SQF, RQF }));

        auto lastNew = [&]() { for (int i = node->calls.size() - 1; i >= 0; i--) if (node->calls[i].first == "getnewaddress") return node->calls[i].second; return json(); };
        ui()->btnReceiveNewAddr->click();
        QTRY_COMPARE(node->count("getnewaddress"), 1);
        QVERIFY(lastNew() == json::array({ "", "pq" }));
        QTRY_COMPARE(ui()->listReceiveAddresses->currentText(), RQS);
        ui()->cmbPQScheme->setCurrentIndex(1);
        ui()->btnReceiveNewAddr->click();
        QTRY_COMPARE(node->count("getnewaddress"), 2);
        QVERIFY(lastNew() == json::array({ "", "pqslh" }));
        ui()->rdioTAddr->setChecked(true);
        ui()->btnReceiveNewAddr->click();
        QTRY_COMPARE(node->count("getnewaddress"), 3);
        QVERIFY(lastNew().is_null());

        ui()->rdioZSAddr->setChecked(true);
        QVERIFY(ui()->exportKey->isVisible() && ui()->exportViewKey->isVisible() && ui()->pb_export_ivk->isVisible());
        QVERIFY(!ui()->cmbPQScheme->isVisible());

        // A network without PQREADY, and none of its addresses in the wallet
        ui()->rdioPQAddr->setChecked(true);
        node->results["getblockchaininfo"]["upgrades"] = json::object();
        node->results["getblockchaininfo"]["consensus"] = { {"chaintip", "374d694f"}, {"nextblock", "374d694f"} };
        node->results["listunspent"] = json::array();
        node->results["getaddressesbyaccount"] = json::array({ SADDR.toStdString() });
        refresh();
        QTRY_VERIFY(!ui()->rdioPQAddr->isVisible());
        QVERIFY(ui()->rdioZSAddr->isChecked());
    }

    // The node has no key to give for a post-quantum address, and its error is not a key
    void exportAllKeys() {
        node->results["getaddressesbyaccount"] = json::array({ SADDR.toStdString(), RQF.toStdString() });
        node->results["dumpprivkey"] = "K1";
        node->results["z_exportkey"] = "secret";
        open();
        QList<QPair<QString, QString>> keys;
        w->getRPC()->fetchAllPrivKeys([&](auto k) { keys = k; });
        QTRY_COMPARE(keys.size(), 2);
        QCOMPARE(node->count("dumpprivkey"), 1);
        ui()->actionExport_All_Private_Keys->trigger();
        QCOMPARE(others.size(), 1);
        QVERIFY2(others[0].contains("back up wallet.dat"), qPrintable(others[0]));
        QTRY_COMPARE(node->count("dumpprivkey"), 2);
        QTest::qWait(150);

        node->results["getaddressesbyaccount"] = json::array({ RQF.toStdString() });
        keys.clear();
        w->getRPC()->fetchAllPrivKeys([&](auto k) { keys = k; });
        QTRY_COMPARE(keys.size(), 1);
        QCOMPARE(node->count("dumpprivkey"), 2);

        // Coins at a post-quantum address that the node does not list are left out just the same
        node->results["getaddressesbyaccount"] = json::array({ SADDR.toStdString() });
        node->coin(RQS, 2);
        refresh();
        QTRY_VERIFY(w->getRPC()->getAllPQAddresses().isEmpty() && !w->getRPC()->getPQCoins().isEmpty());
        ui()->actionExport_All_Private_Keys->trigger();
        QCOMPARE(others.size(), 2);
        QVERIFY2(others[1].contains("back up wallet.dat"), qPrintable(others[1]));
        QTest::qWait(300);
    }

    void realNode() {
        const QString conf = qEnvironmentVariable("PQSPEND_CONF"), from = qEnvironmentVariable("PQSPEND_FROM"), what = qEnvironmentVariable("PQSPEND_DO");
        if (conf.isEmpty()) QSKIP("set PQSPEND_CONF, PQSPEND_FROM and PQSPEND_DO to run this against a node");
        QFile f(conf);
        QVERIFY(f.open(QIODevice::ReadOnly));
        writeConf(f.readAll());
        Settings::getInstance()->setAutoShield(true);
        w = std::make_unique<MainWindow>();
        w->show();
        QTRY_VERIFY_WITH_TIMEOUT(w->isPaymentsReady() && gate().state(FeatureGate::PQREADY) == State::Active, 30000);
        QTRY_VERIFY(!w->getRPC()->getDefaultSaplingAddress().isEmpty() && !w->getRPC()->getDefaultTAddress().isEmpty());
        const QString to = w->getRPC()->getDefaultTAddress();
        qInfo() << "menu" << menu(from);
        QStringList sent;
        connect(ui()->statusBar, &QStatusBar::messageChanged, this, [&](const QString& m) { if (m.contains("txid:")) sent << m; });
        if (what == "shield") choose(from, SHIELD);
        else {
            form(from, to, "0.5");
            if (what == "max") ui()->Max1->setChecked(true);
            send();
        }
        auto fees = [&]() { return sent.filter("(fee ").size(); };
        QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty() || (what == "closed" ? !sent.isEmpty() : fees() >= qEnvironmentVariableIntValue("PQSPEND_CALLS")), 60000);
        QTest::qWait(1000);
        qInfo() << "dialogs" << dialogs << "sent" << sent << "errors" << errors;
        QVERIFY(errors.isEmpty());
        QCOMPARE(dialogs.size(), qEnvironmentVariableIntValue("PQSPEND_CALLS"));
        if (what == "closed") QVERIFY(!menu(from).contains(SHIELD));
    }
};

QTEST_MAIN(PqSpendTest)
#include "pqspend_test.moc"
