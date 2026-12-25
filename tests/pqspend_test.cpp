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
    void coin(const QString& addr, double amount, bool reward = false) {
        results["listunspent"].push_back({ {"txid", std::string(64, 'd')}, {"vout", 0}, {"generated", reward}, {"address", addr.toStdString()},
                                           {"amount", amount}, {"confirmations", 7}, {"spendable", true} });
    }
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
        if (m == "z_sendmany" || m == "z_mergetoaddress" || m == "z_shieldcoinbase") {
            const std::string opid = "opid-" + std::to_string(++ops);
            if (m == "z_sendmany") result = opid;
            else {
                result = !queued[m].isEmpty() ? queued[m].takeFirst() : m == "z_mergetoaddress" ? merged(0, 0) : shielded(0, 0);
                result["opid"] = opid;
            }
        } else if (m == "z_getoperationstatus") {
            result = json::array();
            for (int i = 1; i <= ops; i++)
                result.push_back({ {"id", "opid-" + std::to_string(i)}, {"status", "success"}, {"result", { {"txid", TXID} }} });
        } else if (results.contains(m)) result = results[m];
        else ok = false;
        const json reply = ok
            ? json{ {"result", result}, {"error", nullptr}, {"id", "someid"} }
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
    int                           accept = 99;  // how many confirm dialogs to accept; the rest are cancelled

    void answerDialog() {
        auto d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (d == nullptr) return;
        if (auto box = qobject_cast<QMessageBox*>(d)) {
            errors << box->text();
            box->accept();
            return;
        }
        QStringList text;
        for (auto l : d->findChildren<QLabel*>()) if (!l->isHidden()) text << l->text();
        if (d->objectName() != "confirm") {
            others << text.join("|");
            return d->reject();
        }
        dialogs << text.join("|");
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

        QCOMPARE(PqSpend::restOf(MockNode::merged(3, 0.25)).coins, 3);
        QCOMPARE(PqSpend::restOf(MockNode::merged(3, 0.25)).value, 0.25);
        QCOMPARE(PqSpend::restOf(MockNode::shielded(2, 6.25)).value, 6.25);
        QCOMPARE(PqSpend::restOf("opid-1").coins, 0);
        QCOMPARE(PqSpend::opidOf("opid-1"), QString("opid-1"));
        QCOMPARE(PqSpend::opidOf({ {"opid", "opid-2"} }), QString("opid-2"));
        QCOMPARE(*PqSpend::feeOf({ {"fee", -0.000175} }), 0.000175);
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
        node->queued["z_mergetoaddress"] << MockNode::merged(7, 0.75);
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
    }

    // The mining rewards, until none is left, then the other coins; each call confirmed by itself
    void shield() {
        node->coin(RQF, 6.25, true);
        node->coin(RQF, 5);
        node->queued["z_shieldcoinbase"] << MockNode::shielded(2, 1.25) << MockNode::shielded(0, 0);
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
