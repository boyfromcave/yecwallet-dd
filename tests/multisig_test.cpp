// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

// Offline QTest for the shared-address screens (MultisigTab), under QT_QPA_PLATFORM=offscreen with no
// node. FakeNode answers from tests/data/multisig, one file per RPC answer; its README says where they
// come from. The overHttp case puts a real Connection in front of a loopback server.

#include <QtTest>
#include <QComboBox>
#include <QGroupBox>
#include <QLineEdit>
#include <QScrollArea>
#include <QSpinBox>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextEdit>

#include "connection.h"
#include "featuregate.h"
#include "multisig.h"
#include "multisigrpc.h"
#include "multisigtab.h"
#include "settings.h"

using json = nlohmann::json;
using namespace Multisig;
namespace Rpc = MultisigRpc;

static const char* const SECRET = "SECRET-7f3a9c";     // in every answer, in a field the contract does not have

static json fixture(const QString& path) {
    QFile f(QFINDTESTDATA("data/" + path + ".json"));
    if (!f.open(QIODevice::ReadOnly)) qFatal("no fixture %s", qPrintable(path));
    return json::parse(f.readAll().toStdString());
}
static json ms(const QString& name) { return fixture("multisig/" + name); }
static QString str(const json& j) { return QString::fromStdString(j.get<std::string>()); }

static const QString SHARED    = "rqk3hu6h6ZYezJauVy2Qg9GE218oU3hnt7RCjaU8G4toYWbis8r8A";
static const QString KEY1      = "rqf2tVDcDiCv1rkjYDuyxrQmKPpe6jAdAHaKRaBFJqsdwojAnGHL4";     // this wallet's
static const QString KEY2      = "rqf3GFAQX1DyGJMZA2ppMoCpriZ2XiEJ9gd6D2u1qBn7o8eP1HJhx";
static const QString KEY3      = "rqf4B9nKyV57BMRgimpMQe5CqRmZYddnWx4SHb1uXxi5VsDqrWYYU";
static const QString RECIPIENT = "rqf2nDZBpMsCN23uccnAhB8ZmQLCHZZbhd9g57VwPk5HRmskCZHgm";
static const QString OUTSIDER  = "rqf4CV9YmCxFCeiSQQHBQZTC8wWQx7gNwms17UUkCjktX4SZycAjo";

// Answers wait until settle(), so a test can look at the screen in between
struct FakeNode {
    struct Call { QString method; json params; };
    QList<Call>                  calls;
    QMap<QString, json>          results;       // by method
    QMap<QString, json>          errors;        // by method: the error object; wins over a result
    QMap<QString, json>          decodes;       // by container
    QMap<QString, json>          holders;       // by address: pqmultisig_getkey
    QList<std::function<void()>> pending;

    FakeNode() {
        const json containers = ms("containers");
        for (auto it = containers.begin(); it != containers.end(); ++it)
            decodes[str(it.value())] = ms("decode-" + QString::fromStdString(it.key()));
        for (const char* m : { "create", "newkey", "import", "list", "newtx", "sign", "combine", "finalize" })
            results[QString("pqmultisig_") + m] = ms(m);
        holders[KEY1] = ms("getkey");
    }

    Client::Transport transport() {
        return [this](const QString& method, const json& params, Client::Ok ok, Client::Failed failed) {
            calls << Call{ method, params };
            json error, result;
            if (errors.contains(method)) error = errors[method];
            else if (method == Rpc::DECODE) {
                const QString c = str(params[0]);
                if (decodes.contains(c)) result = decodes[c];
                else error = ms("error-container-malformed");
            } else if (method == Rpc::GETKEY) {
                const QString a = str(params[0]);
                if (holders.contains(a)) result = holders[a];
                else error = ms("error-no-key");
            } else if (results.contains(method)) result = results[method];
            else error = ms("error-method-not-found");
            if (result.is_object()) { result["privkey"] = SECRET; result["seed"] = SECRET; }
            if (error.is_null()) pending << [=]() { ok(result); };
            else pending << [=]() { failed(str(error["message"]), error["code"].get<int>()); };
        };
    }
    void settle() {
        while (!pending.isEmpty()) pending.takeFirst()();
    }
    int count(const char* method) const {
        return int(std::count_if(calls.begin(), calls.end(), [=](const Call& c) { return c.method == method; }));
    }
    json last(const char* method) const {
        for (int i = calls.size() - 1; i >= 0; --i) if (calls[i].method == method) return calls[i].params;
        return json();
    }
};

static QStringList logged;
static void takeLog(QtMsgType, const QMessageLogContext&, const QString& m) { logged << m; }

class MultisigTest : public QObject {
    Q_OBJECT

    QTemporaryDir                   dir;
    std::unique_ptr<FakeNode>       node;
    std::unique_ptr<FeatureGate>    gate;
    std::unique_ptr<MultisigTab>    tab;
    QStringList                     toOpen;         // what the open dialog gives
    QString                         toSave;         // what the save dialog gives; empty: cancelled
    QStringList                     asked;          // the texts of the confirmations
    bool                            answer = true;
    QStringList                     seen;           // every text any screen had, for noSecretAnywhere

    template <class T> T* get(const char* name) {
        T* w = tab->findChild<T*>(name);
        if (w == nullptr) qFatal("no widget %s", name);
        return w;
    }
    QString text(const char* label) { return get<QLabel>(label)->text(); }
    QPushButton* button(const char* name) { return get<QPushButton>(name); }
    void click(const char* name) { look(); button(name)->click(); node->settle(); look(); }
    // Not hidden itself, nor inside something hidden, up to its page
    bool shown(const char* name) {
        for (QWidget* w = get<QWidget>(name); w != nullptr; w = w->parentWidget()) {
            if (qobject_cast<QScrollArea*>(w->parentWidget() ? w->parentWidget()->parentWidget() : nullptr)) return true;
            if (w->isHidden()) return false;
        }
        return true;
    }
    QStringList column(const char* table, int c) {
        auto* t = get<QTableWidget>(table);
        QStringList l;
        for (int r = 0; r < t->rowCount(); ++r) l << (t->item(r, c) ? t->item(r, c)->text() : QString());
        return l;
    }
    QStringList allText() {
        QStringList l;
        for (QLabel* w : tab->findChildren<QLabel*>()) l << w->text() << w->toolTip();
        for (QLineEdit* w : tab->findChildren<QLineEdit*>()) l << w->text() << w->toolTip();
        for (QAbstractButton* w : tab->findChildren<QAbstractButton*>()) l << w->text() << w->toolTip();
        for (QComboBox* w : tab->findChildren<QComboBox*>()) for (int i = 0; i < w->count(); ++i) l << w->itemText(i) << w->itemData(i).toString();
        for (QTableWidget* w : tab->findChildren<QTableWidget*>())
            for (int r = 0; r < w->rowCount(); ++r)
                for (int c = 0; c < w->columnCount(); ++c)
                    if (w->item(r, c)) l << w->item(r, c)->text() << w->item(r, c)->toolTip();
        return l;
    }
    void look() { seen << allText(); }

    void chain(int tip, const char* state = "in-use") {
        json j = fixture(QString("blockchaininfo/beta7-regtest-") + state);
        if (tip >= 0) j["blocks"] = j["headers"] = j["estimatedheight"] = tip;
        QVERIFY(gate->applyBlockchainInfo(j));
        list();             // as the wallet does at every refresh
    }
    QString container(const char* name) { return str(ms("containers")[name]); }
    QString file(const QString& name, const QByteArray& data) {
        QFile f(dir.filePath(name));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(data) != data.size()) qFatal("cannot write");
        return f.fileName();
    }
    QByteArray contents(const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    void open(std::initializer_list<const char*> names) {
        toOpen.clear();
        for (const char* n : names) toOpen << file(QString(n) + ".ypmt", container(n).toLatin1() + "\n");
        click("btnOpen");
    }
    void list() { tab->refresh(); node->settle(); }
    void addKey(const QString& key) { get<QLineEdit>("txtKey")->setText(key); click("btnAddKey"); }
    void payTo(int row, const QString& address, const QString& amount) {
        auto* t = get<QTableWidget>("tblPay");
        while (t->rowCount() <= row) button("btnAddRow")->click();
        t->setItem(row, 0, new QTableWidgetItem(address));
        t->setItem(row, 1, new QTableWidgetItem(amount));
    }

private slots:
    void initTestCase() {
        QVERIFY(dir.isValid());
        QCoreApplication::setOrganizationName("yecwallet-test");
        QCoreApplication::setApplicationName("multisig-test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.filePath("settings"));
        Settings::init();
    }
    void init() {
        node = std::make_unique<FakeNode>();
        gate = std::make_unique<FeatureGate>();
        tab  = std::make_unique<MultisigTab>();
        toOpen.clear(); toSave.clear(); asked.clear(); answer = true;
        tab->setTransport(node->transport());
        tab->setFeatureGate(gate.get());
        tab->openFn    = [this](const QString&, const QString&) { return toOpen; };
        tab->saveFn    = [this](const QString&, const QString& name, const QString&) { seen << name; return toSave; };
        tab->confirmFn = [this](const QString&, const QString& t) { asked << t; return answer; };
        chain(-1);
        qInstallMessageHandler(takeLog);
    }
    void cleanup() {
        qInstallMessageHandler(nullptr);
        look();
        const QStringList all = seen + asked + logged;
        for (const QString& t : all) QVERIFY2(!t.contains(SECRET), qPrintable(t));
        QVERIFY2(logged.isEmpty(), qPrintable(logged.join("\n")));      // these screens write no log at all
        seen.clear(); logged.clear();
        tab.reset(); gate.reset(); node.reset();
    }

    // ── The model ─────────────────────────────────────────────────────────────────────────

    void amounts() {
        QCOMPARE(parseAmount("1"), std::optional<qint64>(100000000));
        QCOMPARE(parseAmount(" 0.00000001 "), std::optional<qint64>(1));
        QCOMPARE(parseAmount("20999999.99999999"), std::optional<qint64>(2099999999999999));
        QCOMPARE(parseAmount("21000000"), std::optional<qint64>(MAX_MONEY));
        for (const char* bad : { "", "0", "0.0", "-1", "+1", "1,5", "1.", ".5", "1.123456789", "21000000.00000001", "1e3", "1 000", "0x10", "abc" })
            QVERIFY2(!parseAmount(bad), bad);
        QCOMPARE(zatOf(json::parse("0.69966485")), std::optional<qint64>(69966485));
        QCOMPARE(zatOf(json::parse("20999999.99999999")), std::optional<qint64>(2099999999999999));
        QCOMPARE(zatOf(json::parse("0")), std::optional<qint64>(0));
        for (const char* bad : { "-0.1", "21000001", "\"1\"", "null", "true" }) QVERIFY2(!zatOf(json::parse(bad)), bad);
        QCOMPARE(plainYec(5), QString("0.00000005"));
        QCOMPARE(plainYec(123456789012), QString("1234.56789012"));
    }

    // The addresses of the specification's worked example (3.8), on the three networks
    void sharedAddresses() {
        QCOMPARE(sharedAddress("regtest", 1, { KEY1, KEY2, KEY3 }), QString("rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6"));
        QCOMPARE(sharedAddress("regtest", 2, { KEY3, KEY1, KEY2 }), SHARED);
        QCOMPARE(sharedAddress("regtest", 3, { KEY2, KEY3, KEY1 }), QString("rqk43zdpbUGj5B8UGQ2HDQrGMDfKUsC7sTVsePWgdrMTcNEkMomsr"));
        QCOMPARE(sharedAddress("main", 2, { "sqf2tFBjH1Mz7bS9rpet4ufaqDNnk3rhpVGw1BNCs9Kq6KrCXSW9k", "sqf3G18XaJP3N32yUdZiTrTeNY7BB2vNotKhne5yPVEJwemRE53bU",
                                            "sqf4AukT2nEBH6773NZFWhL2MFKiBxKsB9m3sCCs6GAGePLqezvH8" }), QString("sqk3hf4p9rhj63GKpZmJnCX3Xpgx7NPsYK7pKBf5pNLzh2ikthyy1"));
        QVERIFY(sharedAddress("regtest", 2, { KEY1, KEY1 }).isEmpty());
        QVERIFY(sharedAddress("regtest", 4, { KEY1, KEY2, KEY3 }).isEmpty());
        QVERIFY(sharedAddress("test", 2, { KEY1, KEY2, KEY3 }).isEmpty());
        QCOMPARE(decodeAddress("tqk3hR2wD9roBmwk9AWCtFms3eF6kh5xCWpRtnr3NfoBqYqgpiZJE").network, QString("test"));
    }

    void accountFileRefused_data() {
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<QString>("says");
        auto row = [](const char* name, const std::function<void(json&)>& change, const char* says) {
            json r = ms("create")["record"];
            change(r);
            QTest::newRow(name) << QByteArray::fromStdString(r.dump()) << QString(says);
        };
        QTest::newRow("not json") << QByteArray("hello") << "not an account file";
        QTest::newRow("a list")   << QByteArray("[1]")   << "not an account file";
        row("another type",    [](json& r) { r["type"] = "other"; },            "not an account file");
        row("version",         [](json& r) { r["version"] = 2; },               "version");
        row("network",         [](json& r) { r["network"] = "main"; },          "another network");
        row("k changed",       [](json& r) { r["k"] = 1; },                     "was changed");
        row("address changed", [](json& r) { r["address"] = "rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6"; }, "was changed");
        row("order",           [](json& r) { std::swap(r["keys"][0], r["keys"][1]); }, "was changed");
        row("co-signer swapped", [](json& r) { r["keys"][2] = OUTSIDER.toStdString(); }, "was changed");
        row("a key twice",     [](json& r) { r["keys"][1] = r["keys"][0]; },    "already in the list");
        row("a mistyped key",  [](json& r) { r["keys"][1] = "rqf3GFAQX1DyGJMZA2ppMoCpriZ2XiEJ9gd6D2u1qBn7o8eP1HJhy"; }, "typing mistake");
        row("n",               [](json& r) { r["n"] = 4; },                     "number of co-signers");
        row("k 0",             [](json& r) { r["k"] = 0; },                     "number of co-signers");
        row("scheme",          [](json& r) { r["scheme"] = 1; },                "damaged");
        row("a field more",    [](json& r) { r["note"] = "x"; },                "damaged");
        row("a field less",    [](json& r) { r.erase("scheme"); },              "damaged");
    }
    void accountFileRefused() {
        QFETCH(QByteArray, data);
        QFETCH(QString, says);
        toOpen = { file("account.json", data) };
        click("btnLoadRecord");
        QVERIFY2(text("lblJoinStatus").contains(says), qPrintable(text("lblJoinStatus")));
        QVERIFY(!shown("btnJoin"));
        QCOMPARE(node->count(Rpc::IMPORT), 0);
    }

    void everyErrorHasWords() {
        for (const char* id : { "k-out-of-range", "n-out-of-range", "k-not-relayable", "duplicate-key", "key-scheme", "key-invalid", "record-mismatch",
                                "unknown-policy", "container-malformed", "container-version", "container-network", "container-shape", "container-mismatch",
                                "branch-changed", "expired", "amount-mismatch", "amounts-unknown", "no-key", "signature-invalid", "incomplete", "not-active",
                                "too-many-inputs", "expirydelta-out-of-range" }) {
            for (const char* more : { "", ": some detail" }) {
                const QString t = explain(QString("pqmultisig-") + id + more, -8);
                QVERIFY2(!t.contains("pqmultisig") && !t.contains("refused:") && t.size() > 25, qPrintable(t));
            }
        }
        QVERIFY(explain(str(ms("error-too-many-inputs")["message"]), -8).contains("12.50000000"));
        QVERIFY(explain(str(ms("error-wallet-locked")["message"]), -13).contains("locked"));
        QVERIFY(explain("Method not found", -32601).contains("6.25.0-beta7"));
        QVERIFY(explain("something else", -4).contains("something else"));
    }

    // ── 1. Create ─────────────────────────────────────────────────────────────────────────

    void create() {
        QCOMPARE(get<QSpinBox>("spinK")->value(), 2);
        QCOMPARE(get<QSpinBox>("spinN")->value(), 3);
        QVERIFY(text("lblLoss").contains("Up to 1 of the 3 keys"));
        click("btnMyKey");
        QCOMPARE(get<QLineEdit>("txtMyKey")->text(), KEY1);
        QVERIFY(!button("btnMyKey")->isEnabled());      // one key for one address
        QVERIFY(!button("btnMake")->isEnabled());
        addKey(KEY3);
        QVERIFY(!button("btnMake")->isEnabled());
        addKey(KEY2);
        QCOMPARE(column("tblKeys", 0), QStringList({ KEY1, KEY3, KEY2 }));
        QCOMPARE(column("tblKeys", 1), QStringList({ "this wallet", "another co-signer", "another co-signer" }));
        QVERIFY(!shown("btnSaveRecord"));
        click("btnMake");
        QCOMPARE(node->last(Rpc::CREATE), json::array({ 2, json::array({ KEY1.toStdString(), KEY3.toStdString(), KEY2.toStdString() }) }));

        // Made, not saved: the address is nowhere on the page
        QVERIFY(shown("btnSaveRecord"));
        QVERIFY(!shown("txtAddress"));
        QVERIFY(text("lblSaveWarning").contains("Your recovery phrase alone cannot restore this address"));
        QVERIFY(text("lblSaveLoss").contains("lost for ever"));
        auto hidden = [this]() { return get<QLineEdit>("txtAddress")->text().isEmpty() && !text("lblCreateStatus").contains(SHARED); };
        QVERIFY(hidden());
        click("btnSaveRecord");                         // cancelled
        QVERIFY(hidden());
        QVERIFY(text("lblCreateStatus").contains("not saved yet"));
        toSave = dir.filePath("no/such/folder/a.json");
        click("btnSaveRecord");
        QVERIFY(hidden());
        QVERIFY(text("lblCreateStatus").contains("could not be saved"));
        QCOMPARE(node->count(Rpc::IMPORT), 0);

        toSave = dir.filePath("made.json");
        get<QLineEdit>("txtLabel")->setText("Club money");
        node->errors[Rpc::IMPORT] = ms("error-wallet-locked");
        click("btnSaveRecord");
        QVERIFY(hidden());
        QVERIFY(text("lblCreateStatus").contains("locked"));
        node->errors.clear();
        click("btnSaveRecord");
        QCOMPARE(json::parse(contents(toSave).toStdString()), ms("create")["record"]);
        QCOMPARE(node->last(Rpc::IMPORT), json::array({ ms("create")["record"], "Club money", false }));
        QVERIFY(shown("txtAddress"));
        QCOMPARE(get<QLineEdit>("txtAddress")->text(), SHARED);
        QVERIFY(!shown("btnSaveRecord"));
        QVERIFY(text("lblCompare").contains("Compare this address"));
    }

    // Changing the co-signers after the address was made takes it away
    void createChangedAfterwards() {
        for (const QString& k : { KEY1, KEY2, KEY3 }) addKey(k);
        click("btnMake");
        QVERIFY(shown("btnSaveRecord"));
        get<QSpinBox>("spinK")->setValue(1);
        QVERIFY(!shown("btnSaveRecord"));
        QVERIFY(button("btnMake")->isEnabled());
        // The node answers for k = 2 again
        click("btnMake");
        QVERIFY(text("lblCreateStatus").contains("does not fit what you entered"));
        QVERIFY(!shown("btnSaveRecord"));
    }

    void createNodeAnswersAnotherAddress() {
        for (const QString& k : { KEY1, KEY2, KEY3 }) addKey(k);
        node->results[Rpc::CREATE]["address"] = "rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6";
        click("btnMake");
        QVERIFY(text("lblCreateStatus").contains("No address was made"));
        // Another co-signer in the node's record, with an address that fits it
        json r = ms("create")["record"];
        QStringList keys = policyOrder({ KEY1, KEY2, OUTSIDER });
        r["keys"] = json::array({ keys[0].toStdString(), keys[1].toStdString(), keys[2].toStdString() });
        r["address"] = sharedAddress("regtest", 2, keys).toStdString();
        node->results[Rpc::CREATE]["record"]  = r;
        node->results[Rpc::CREATE]["address"] = r["address"];
        click("btnMake");
        QVERIFY(text("lblCreateStatus").contains("No address was made"));
        QVERIFY(!shown("btnSaveRecord"));
    }

    void limits() {
        auto* n = get<QSpinBox>("spinN");
        auto* k = get<QSpinBox>("spinK");
        QCOMPARE(n->maximum(), 16); QCOMPARE(n->minimum(), 2); QCOMPARE(k->minimum(), 1);
        n->setValue(16); QCOMPARE(k->maximum(), 5);
        k->setValue(5);
        n->setValue(2);  QCOMPARE(k->maximum(), 2); QCOMPARE(k->value(), 2);
        QVERIFY(text("lblLoss").contains("If one key is lost, the coins are lost for ever"));
    }

    void cosignerRefused_data() {
        QTest::addColumn<QString>("address");
        QTest::addColumn<QString>("says");
        QTest::newRow("duplicate")       << KEY1 << "already in the list";
        QTest::newRow("wrong checksum")  << "rqf3GFAQX1DyGJMZA2ppMoCpriZ2XiEJ9gd6D2u1qBn7o8eP1HJhy" << "typing mistake";
        QTest::newRow("letter missing")  << KEY2.left(52) << "typing mistake";
        QTest::newRow("bad letter")      << "rqf0" + KEY2.mid(4) << "typing mistake";
        QTest::newRow("another network") << "sqf3G18XaJP3N32yUdZiTrTeNY7BB2vNotKhne5yPVEJwemRE53bU" << "another network (main)";
        QTest::newRow("shared")          << SHARED << "shared address, not the address of one co-signer";
        QTest::newRow("nothing")         << "  " << "no address in it";
        QTest::newRow("account file")    << QString::fromStdString(ms("create")["record"].dump()) << "looks like an account file";
        // From tests/data/pq_address_vectors.json and the Bonsai version of bonsai.md 4, made with this file's encoder below
        QTest::newRow("SLH-DSA")         << pq("4c5655") << "SLH-DSA";
        QTest::newRow("Bonsai")          << pq("4c5477") << "Bonsai";
        QTest::newRow("YED")             << pq("571444") << "not a co-signer address";
    }
    void cosignerRefused() {
        QFETCH(QString, address);
        QFETCH(QString, says);
        addKey(KEY1);
        QCOMPARE(column("tblKeys", 0).size(), 1);
        addKey(address);
        QVERIFY2(text("lblCreateStatus").contains(says), qPrintable(text("lblCreateStatus")));
        QCOMPARE(column("tblKeys", 0), QStringList({ KEY1 }));
    }
    void prefixes() {
        QVERIFY(pq("4c5655").startsWith("rqs"));
        QVERIFY(pq("4c5477").startsWith("rqb"));
        QVERIFY(pq("571444").startsWith("yrf"));
        QCOMPARE(pq("4c54ef").left(3), QString("rqf"));
        QCOMPARE(decodeAddress(pq("4c54ef")).kind, Address::Falcon);
    }

    void cosignersFromFile() {
        toOpen = { file("keys.txt", (KEY1 + "\r\n" + KEY2 + ", " + KEY3 + "\n").toLatin1()) };
        click("btnLoadKeys");
        QCOMPARE(column("tblKeys", 0), QStringList({ KEY1, KEY2, KEY3 }));
        QVERIFY(button("btnMake")->isEnabled());
        get<QTableWidget>("tblKeys")->setCurrentCell(1, 0);
        click("btnRemoveKey");
        QCOMPARE(column("tblKeys", 0), QStringList({ KEY1, KEY3 }));
        toOpen = { file("big.txt", QByteArray(70000, 'a')) };
        click("btnLoadKeys");
        QVERIFY(text("lblCreateStatus").contains("too large"));
    }

    // ── 2. Join ───────────────────────────────────────────────────────────────────────────

    void joinWithKey() {
        toOpen = { file("account.json", QByteArray::fromStdString(ms("create")["record"].dump())) };
        button("btnLoadRecord")->click();
        QVERIFY(!button("btnJoin")->isEnabled());       // not before the node has said whose keys they are
        node->settle();
        QVERIFY(text("lblJoin").contains(SHARED));
        QCOMPARE(column("tblJoin", 1), QStringList({ "this wallet", "another co-signer", "another co-signer" }));
        QCOMPARE(button("btnJoin")->text(), QString("Add to this wallet"));
        click("btnJoin");
        QCOMPARE(node->last(Rpc::IMPORT), json::array({ ms("create")["record"], "", false }));
        QVERIFY(text("lblJoinStatus").contains("This wallet can sign"));
    }

    void joinWatchOnly() {
        node->holders.clear();
        node->results[Rpc::IMPORT] = ms("import-watch-only");
        toOpen = { file("account.json", QByteArray::fromStdString(ms("create")["record"].dump())) };
        click("btnLoadRecord");
        QCOMPARE(button("btnJoin")->text(), QString("Add as watch only"));
        QVERIFY(text("lblJoin").contains("None of its keys was found in this wallet"));
        click("btnJoin");
        QVERIFY(text("lblJoinStatus").contains("watch only"));
    }

    // The node does not say whose key it is: the file cannot be added as watch only by mistake
    void joinHolderNotKnown() {
        toOpen = { file("account.json", QByteArray::fromStdString(ms("create")["record"].dump())) };
        for (const char* e : { "wallet-locked", "method-not-found" }) {
            node->errors[Rpc::GETKEY] = ms(QString("error-") + e);
            click("btnLoadRecord");
            QVERIFY(!button("btnJoin")->isEnabled());
            QVERIFY(!text("lblJoinStatus").isEmpty());
            QCOMPARE(column("tblJoin", 1)[0], QString("not checked yet"));
        }
        addKey(KEY1);
        QCOMPARE(column("tblKeys", 1), QStringList({ "not known" }));
        // Any other refusal means: not in this wallet
        node->errors[Rpc::GETKEY] = { {"code", -4}, {"message", "not in this wallet"} };
        click("btnLoadRecord");
        QCOMPARE(button("btnJoin")->text(), QString("Add as watch only"));
        QVERIFY(button("btnJoin")->isEnabled());
    }

    // The node answers for another address, or claims a key that is not one of the co-signers
    void importAnswersAnother_data() {
        QTest::addColumn<QString>("field");
        QTest::newRow("address") << "address";
        QTest::newRow("mykeys")  << "mykeys";
    }
    void importAnswersAnother() {
        QFETCH(QString, field);
        if (field == "address") node->results[Rpc::IMPORT]["address"] = "rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6";
        else node->results[Rpc::IMPORT]["mykeys"] = json::array({ OUTSIDER.toStdString() });
        for (const QString& k : { KEY1, KEY2, KEY3 }) addKey(k);
        click("btnMake");
        toSave = dir.filePath("another.json");
        click("btnSaveRecord");
        QVERIFY(text("lblCreateStatus").contains("does not fit the account file"));
        QVERIFY(!shown("txtAddress"));
        QVERIFY(get<QLineEdit>("txtAddress")->text().isEmpty());
    }

    void joinWithRescan() {
        QSignalSpy began(tab.get(), &MultisigTab::rescanStarted), ended(tab.get(), &MultisigTab::rescanEnded);
        toOpen = { file("account.json", QByteArray::fromStdString(ms("create")["record"].dump())) };
        click("btnLoadRecord");
        get<QCheckBox>("chkRescan")->setChecked(true);
        get<QSpinBox>("spinRescan")->setValue(120);
        button("btnJoin")->click();
        QCOMPARE(began.count(), 1); QCOMPARE(ended.count(), 0);
        node->settle();
        QCOMPARE(ended.count(), 1);
        QCOMPARE(node->last(Rpc::IMPORT), json::array({ ms("create")["record"], "", true, 120 }));
        // And when it fails
        click("btnLoadRecord");
        get<QCheckBox>("chkRescan")->setChecked(true);
        node->errors[Rpc::IMPORT] = ms("error-record-mismatch");
        click("btnJoin");
        QCOMPARE(began.count(), 2); QCOMPARE(ended.count(), 2);
        QVERIFY(text("lblJoinStatus").contains("was not added"));
    }

    // ── 3. Spend ──────────────────────────────────────────────────────────────────────────

    void newPayment() {
        payTo(0, RECIPIENT, "0.3");
        get<QSpinBox>("spinExpiry")->setValue(1152);
        QCOMPARE(get<QSpinBox>("spinExpiry")->minimum(), 4);
        QCOMPARE(get<QSpinBox>("spinExpiry")->maximum(), 34560);
        QVERIFY(text("lblExpiryTime").contains("about 24 hours"));
        click("btnNewPayment");
        QCOMPARE(node->last(Rpc::NEWTX), json::array({ SHARED.toStdString(),
            json::array({ json{ {"address", RECIPIENT.toStdString()}, {"amount", "0.30000000"} } }), json{ {"expirydelta", 1152} } }));
        reviewIsRight("0 of 3 signed (2 needed)");
        QVERIFY(button("btnSign")->isEnabled());
        QVERIFY(!button("btnSend")->isEnabled());
        toSave = dir.filePath("out.ypmt");
        click("btnSaveTx");
        QCOMPARE(QString::fromLatin1(contents(toSave)), container("unsigned"));
        QVERIFY(!button("btnNewPayment")->isEnabled());     // one payment at a time
        click("btnClose");
        QVERIFY(asked.isEmpty());                           // it was saved
        QVERIFY(button("btnNewPayment")->isEnabled());
    }

    void newPaymentFeeFromAmount() {
        get<QCheckBox>("chkSubtractFee")->setChecked(true);
        payTo(0, RECIPIENT, "0.30033515");                  // 0.3 and the fee
        click("btnNewPayment");
        QCOMPARE(node->last(Rpc::NEWTX)[2], (json{ {"expirydelta", 1152}, {"subtractfee", true} }));
        QVERIFY(shown("tblOutputs"));
        click("btnClose");
        payTo(0, RECIPIENT, "0.3");
        payTo(1, OUTSIDER, "0.1");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("only with one recipient"));
    }

    void payeeRefused_data() {
        QTest::addColumn<QString>("address");
        QTest::addColumn<QString>("amount");
        QTest::addColumn<QString>("says");
        QTest::newRow("comma")     << RECIPIENT << "0,3" << "is not an amount";
        QTest::newRow("no amount") << RECIPIENT << "" << "is not an amount";
        QTest::newRow("too much")  << RECIPIENT << "1.1" << "has only 1.00000000";
        QTest::newRow("empty")     << "" << "" << "Enter a recipient";
        QTest::newRow("mistyped")  << "rqf2nDZBpMsCN23uccnAhB8ZmQLCHZZbhd9g57VwPk5HRmskCZHgn" << "0.3" << "typing mistake";
        QTest::newRow("YED")       << pq("571444") << "0.3" << "YED address";
        QTest::newRow("network")   << "sqf3G18XaJP3N32yUdZiTrTeNY7BB2vNotKhne5yPVEJwemRE53bU" << "0.3" << "another network";
        QTest::newRow("Bonsai")    << pq("4c5477") << "0.3" << "Bonsai is not active";
        QTest::newRow("Yugen")     << "yqrf1" + QString(60, 'q') << "0.3" << "shielded";
        QTest::newRow("Sapling")   << "yregtestsapling1" + QString(75, 'q') << "0.3" << "shielded";
    }
    void payeeRefused() {
        QFETCH(QString, address);
        QFETCH(QString, amount);
        QFETCH(QString, says);
        payTo(0, address, amount);
        click("btnNewPayment");
        QVERIFY2(text("lblPayStatus").contains(says), qPrintable(text("lblPayStatus")));
        QCOMPARE(node->count(Rpc::NEWTX), 0);
    }
    void payeeTwice() {
        payTo(0, RECIPIENT, "0.1");
        payTo(1, RECIPIENT, "0.2");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("there twice"));
    }

    // The node makes something else than what was entered
    void newPaymentIsAnother_data() {
        QTest::addColumn<QString>("name");
        for (const char* n : { "signer2-changed-amount", "signer2-changed-recipient", "signer2" }) QTest::newRow(n) << n;
    }
    void newPaymentIsAnother() {
        QFETCH(QString, name);
        node->results[Rpc::NEWTX]["container"] = ms("containers")[name.toStdString()];
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("another payment than the one you entered"));
        QVERIFY(!shown("tblOutputs"));
    }
    void newPaymentWithAnExtraOutput() {
        json& d = node->decodes[container("unsigned")];
        d["outputs"][1]["amount"] = 0.5;
        d["outputs"].push_back({ {"address", OUTSIDER.toStdString()}, {"amount", 0.19966485}, {"ismultisigchange", false} });
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("another payment than the one you entered"));
        QVERIFY(!shown("tblOutputs"));
    }
    void newPaymentRefusedByNode() {
        node->errors[Rpc::NEWTX] = ms("error-too-many-inputs");
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("First pay a part to the shared address itself"));
        QCOMPARE(column("tblPay", 0), QStringList({ RECIPIENT }));      // what was typed is kept
    }

    // ── 4. Co-sign ────────────────────────────────────────────────────────────────────────

    void coSign() {
        open({ "unsigned" });
        reviewIsRight("0 of 3 signed (2 needed)");
        QCOMPARE(column("tblSigners", 0), QStringList({ KEY1 + " (this wallet)", KEY2, KEY3 }));
        QCOMPARE(column("tblSigners", 1), QStringList({ "not signed", "not signed", "not signed" }));
        QCOMPARE(node->count(Rpc::SIGN), 0);
        QVERIFY(button("btnSign")->isEnabled());
        click("btnSign");
        QCOMPARE(node->last(Rpc::SIGN), json::array({ container("unsigned").toStdString() }));
        reviewIsRight("1 of 3 signed (2 needed)");
        QCOMPARE(column("tblSigners", 1), QStringList({ "signed", "not signed", "not signed" }));
        QVERIFY(!button("btnSign")->isEnabled());
        QVERIFY(text("lblSignHint").contains("This wallet has signed"));
        QVERIFY(text("lblReviewStatus").contains("give it to the next co-signer"));
        answer = false;
        click("btnClose");                                  // not saved: it asks, and stays
        QCOMPARE(asked.size(), 1);
        QVERIFY(shown("tblOutputs"));
        toSave = dir.filePath("signed.ypmt");
        click("btnSaveTx");
        QCOMPARE(QString::fromLatin1(contents(toSave)), container("signer1"));
        click("btnClose");
        QCOMPARE(asked.size(), 1);
        QVERIFY(!shown("tblOutputs"));
        QVERIFY(column("tblOutputs", 1).isEmpty());
    }

    void amountsNotChecked() {
        node->decodes[container("unsigned")] = ms("decode-unsigned-amounts-unknown");
        open({ "unsigned" });
        QVERIFY(shown("tblOutputs"));
        QVERIFY(!button("btnSign")->isEnabled());
        QVERIFY(text("lblAmounts").contains("NOT CHECKED"));
        QVERIFY(text("lblSignHint").contains("may be false"));
        click("btnSign");
        QCOMPARE(node->count(Rpc::SIGN), 0);
        // Any other word than "checked" is not "checked"
        for (const char* word : { "", "Checked", "checked?", "mismatch" }) {
            node->decodes[container("unsigned")]["amounts"] = word;
            click("btnRecheck");
            QVERIFY2(!button("btnSign")->isEnabled(), word);
        }
        // The node has caught up
        node->decodes[container("unsigned")] = ms("decode-unsigned");
        click("btnRecheck");
        QVERIFY(button("btnSign")->isEnabled());
        QVERIFY(text("lblAmounts").startsWith("checked"));
    }

    void amountsNotCheckedOnSend() {
        node->decodes[container("signers12")]["amounts"] = "unknown";
        open({ "signers12" });
        QVERIFY(!button("btnSend")->isEnabled());
        QVERIFY(text("lblSendHint").contains("could not check the amounts"));
    }

    void recheckFindsAnother() {
        open({ "unsigned" });
        node->decodes[container("unsigned")] = ms("decode-signer2-changed-amount");
        click("btnRecheck");
        QVERIFY(text("lblReviewStatus").contains("an amount is different"));
        QVERIFY(!shown("tblOutputs"));
        QVERIFY(!button("btnSign")->isEnabled());
    }

    void expiry() {
        chain(1461);
        open({ "unsigned" });
        QVERIFY(text("lblExpiry").contains("1 blocks left"));
        QVERIFY(button("btnSign")->isEnabled());            // the next block, 1462, can hold it
        chain(1462);
        QVERIFY(text("lblExpiry").contains("EXPIRED at height 1462"));
        QVERIFY(!button("btnSign")->isEnabled());
        QVERIFY(text("lblSignHint").contains("has expired"));
        click("btnClose");
        chain(1461);
        open({ "signers12" });
        QVERIFY(button("btnSend")->isEnabled());
        chain(1462);
        QVERIFY(!button("btnSend")->isEnabled());
        QVERIFY(text("lblSendHint").contains("expired and cannot be sent"));
        click("btnClose");
        open({ "never-expires" });
        QCOMPARE(text("lblExpiry"), QString("never expires"));
        QVERIFY(button("btnSign")->isEnabled());
    }

    void expiredByTheNode() {
        open({ "signers12" });
        node->errors[Rpc::FINALIZE] = ms("error-expired");
        click("btnSend");
        QVERIFY(text("lblReviewStatus").contains("has expired. Nothing was sent"));
        click("btnClose");
        open({ "unsigned" });
        node->errors[Rpc::SIGN] = ms("error-expired");
        click("btnSign");
        QVERIFY(text("lblReviewStatus").contains("has expired"));
        QCOMPARE(column("tblSigners", 1), QStringList({ "not signed", "not signed", "not signed" }));
    }

    void cannotSign_data() {
        QTest::addColumn<int>("what");
        QTest::addColumn<QString>("says");
        QTest::newRow("unknown account") << 0 << "does not know the shared address";
        QTest::newRow("watch only")      << 1 << "holds no key";
        QTest::newRow("not active")      << 2 << "not active";
        QTest::newRow("signed already")  << 3 << "This wallet has signed";
    }
    void cannotSign() {
        QFETCH(int, what);
        QFETCH(QString, says);
        if (what == 0) node->results[Rpc::LIST] = json::array();
        if (what == 1) node->results[Rpc::LIST][0]["mykeys"] = json::array();
        list();
        if (what == 2) chain(-1, "before-use");
        open({ what == 3 ? "signer1" : "unsigned" });
        QVERIFY(shown("tblOutputs"));
        QVERIFY(!button("btnSign")->isEnabled());
        QVERIFY2(text("lblSignHint").contains(says), qPrintable(text("lblSignHint")));
    }

    // More than k may sign, and a wallet with two keys signs with both
    void signMore() {
        node->results[Rpc::LIST][0]["mykeys"] = json::array({ KEY1.toStdString(), KEY2.toStdString() });
        list();
        open({ "signer1" });
        QVERIFY(button("btnSign")->isEnabled());
        node->results[Rpc::SIGN]["container"] = container("signers12").toStdString();
        click("btnSign");
        QVERIFY(text("lblReviewStatus").contains("There are enough signatures"));
        QVERIFY(button("btnSend")->isEnabled());
    }

    void signedFileIsAnother_data() {
        QTest::addColumn<QString>("name");
        // "signer3": somebody else's signature instead of the one that was there
        for (const char* n : { "signer2-changed-amount", "signer2-changed-recipient", "signer2-changed-coin-amount", "signer2-other-payment", "unsigned", "signer3" })
            QTest::newRow(n) << n;
    }
    void signedFileIsAnother() {
        QFETCH(QString, name);
        open({ "signer2" });
        node->results[Rpc::SIGN]["container"] = ms("containers")[name.toStdString()];
        // The number fits the signatures, so that only the comparison can tell
        node->results[Rpc::SIGN]["added"] = 0;
        click("btnSign");
        QVERIFY(text("lblReviewStatus").contains("does not fit the payment you checked"));
        QCOMPARE(column("tblSigners", 1), QStringList({ "not signed", "signed", "not signed" }));     // the open one stays
        reviewIsRight("1 of 3 signed (2 needed)");
    }

    void nothingAdded() {
        open({ "unsigned" });
        node->results[Rpc::SIGN] = ms("sign-nothing-added");
        node->results[Rpc::SIGN]["container"] = container("unsigned").toStdString();
        click("btnSign");
        QVERIFY(text("lblReviewStatus").contains("Nothing was added"));
    }

    void signWalletLocked() {
        open({ "unsigned" });
        node->errors[Rpc::SIGN] = ms("error-wallet-locked");
        click("btnSign");
        QVERIFY(text("lblReviewStatus").contains("The wallet is locked"));
        QVERIFY(button("btnSign")->isEnabled());
    }

    void highFeeWarning() {
        json& d = node->decodes[container("unsigned")];
        d["outputs"][1]["amount"] = 0.6;
        d["fee"] = 0.1;
        open({ "unsigned" });
        QVERIFY(text("lblFee").contains("unusually high"));
    }

    // Descriptions that contradict themselves are not shown
    void oddDescription_data() {
        QTest::addColumn<int>("what");
        QTest::addColumn<QString>("says");
        QTest::newRow("fee is not the difference") << 0 << "contradict";
        QTest::newRow("have")                      << 1 << "contradict";
        QTest::newRow("complete")                  << 2 << "contradict";
        QTest::newRow("change elsewhere")          << 3 << "is not the shared address";
        QTest::newRow("another network")           << 4 << "another network";
        QTest::newRow("no fee")                    << 5 << "not complete";
        QTest::newRow("output without address")    << 6 << "not complete";
        QTest::newRow("k of the account")          << 7 << "does not fit the account file";
        QTest::newRow("version")                   << 8 << "version";
        QTest::newRow("change not said")           << 9 << "not complete";
        QTest::newRow("no answer")                 << 10 << "not complete";
        QTest::newRow("need")                      << 11 << "contradict";
    }
    void oddDescription() {
        QFETCH(int, what);
        QFETCH(QString, says);
        json& d = node->decodes[container("signer2")];
        switch (what) {
            case 0: d["fee"] = 0.0001; break;
            case 1: d["have"] = 2; d["complete"] = true; break;
            case 2: d["complete"] = true; break;
            case 3: d["outputs"][0]["ismultisigchange"] = true; break;
            case 4: d["network"] = "main"; break;
            case 5: d.erase("fee"); break;
            case 6: d["outputs"][0].erase("address"); break;
            case 7: d["n"] = 4; break;
            case 8: d["version"] = 2; break;
            case 9: d["outputs"][1].erase("ismultisigchange"); break;
            case 10: d = json(); break;
            case 11: d["need"] = 1; d["complete"] = true; break;
        }
        open({ "signer2" });
        QVERIFY2(text("lblReviewStatus").contains(says), qPrintable(text("lblReviewStatus")));
        QVERIFY(!shown("tblOutputs"));
        QVERIFY(!button("btnSign")->isEnabled());
    }

    // An own address that is not the shared one is a recipient, and so is an unmarked output to the shared one
    void ownAddressIsARecipient() {
        node->decodes[container("unsigned")]["outputs"][0]["address"] = KEY1.toStdString();
        node->decodes[container("unsigned")]["outputs"][1]["ismultisigchange"] = false;
        open({ "unsigned" });
        QCOMPARE(column("tblOutputs", 0), QStringList({ "Recipient", "Recipient" }));
        QVERIFY(text("lblTotal").contains("to 2 recipient(s)"));
    }

    // On a window of the wallet's size, and on a narrow one, no text of the review is cut off
    void reviewIsReadable() {
        open({ "unsigned" });
        qInstallMessageHandler(nullptr);        // the offscreen platform complains about size hints
        tab->findChild<QTabWidget*>()->setCurrentIndex(2);
        tab->show();
        for (int width : { 1000, 700 }) {
            tab->resize(width, 700);
            QTest::qWait(50);
            for (const char* name : { "lblSource", "lblTotal", "lblFee", "lblExpiry", "lblAmounts", "lblProgress", "lblSignHint", "lblSendHint", "lblExpiryTime" }) {
                auto* l = get<QLabel>(name);
                QVERIFY2(l->isVisible() && l->height() >= l->heightForWidth(l->width()), qPrintable(QString("%1 at %2").arg(name).arg(width)));
            }
        }
        tab->hide();
    }

    // ── 5. Combine and send ───────────────────────────────────────────────────────────────

    void combineAndSend() {
        open({ "signer1", "signer2" });
        QCOMPARE(node->last(Rpc::COMBINE), json::array({ json::array({ container("signer1").toStdString(), container("signer2").toStdString() }) }));
        reviewIsRight("2 of 3 signed (2 needed)");
        QVERIFY(button("btnSend")->isEnabled());
        answer = false;
        click("btnSend");
        QCOMPARE(node->count(Rpc::FINALIZE), 0);
        QVERIFY(asked.last().contains(RECIPIENT) && asked.last().contains("0.30000000") && asked.last().contains("0.00033515") && !asked.last().contains(SHARED));
        answer = true;
        click("btnSend");
        QCOMPARE(node->last(Rpc::FINALIZE), json::array({ container("signers12").toStdString(), true }));
        QVERIFY(text("lblReviewStatus").contains("Sent. Transaction: " + str(ms("finalize")["txid"])));
        QVERIFY(!button("btnSend")->isEnabled());           // not twice
        QVERIFY(!button("btnSign")->isEnabled());
        open({ "signer3" });
        QVERIFY(text("lblReviewStatus").contains("already sent"));
        click("btnClose");
        QCOMPARE(asked.size(), 2);
    }

    void fileRefused_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("says");
        QTest::newRow("another payment")     << "signer2-other-payment"       << "another payment, which spends other coins";
        QTest::newRow("changed amount")      << "signer2-changed-amount"      << "an amount is different: 0.40000000 YEC instead of 0.30000000 YEC";
        QTest::newRow("changed recipient")   << "signer2-changed-recipient"   << "a recipient is different: " + OUTSIDER;
        QTest::newRow("changed coin amount") << "signer2-changed-coin-amount" << "the amount of a coin it spends is different";
        QTest::newRow("another expiry")      << "never-expires"               << "expires at another height";
        QTest::newRow("invalid signature")   << "signer2-bad-signature"       << "is not valid. That co-signer has to sign again";
        QTest::newRow("the same signer")     << "signer1"                     << "The same co-signer counts once";
        QTest::newRow("nobody signed")       << "unsigned"                    << "Nobody has signed it";
    }
    void fileRefused() {
        QFETCH(QString, name);
        QFETCH(QString, says);
        open({ "signer1" });
        const QByteArray n = name.toLatin1();
        open({ n.constData() });
        QVERIFY2(text("lblReviewStatus").contains(says), qPrintable(text("lblReviewStatus")));
        QVERIFY(text("lblReviewStatus").contains(name + ".ypmt was not taken"));
        QCOMPARE(node->count(Rpc::COMBINE), 0);
        reviewIsRight("1 of 3 signed (2 needed)");
        QVERIFY(!button("btnSend")->isEnabled());
    }

    void sameSignerTwiceInOneFile() {
        json& d = node->decodes[container("signers12")];
        d["signers"][1]["key"] = KEY1.toStdString();
        open({ "signers12" });
        QVERIFY(text("lblReviewStatus").contains("two signatures of the same co-signer"));
        QVERIFY(!shown("tblOutputs"));
    }

    void signerOutsideTheSet() {
        node->decodes[container("signers12")]["signers"][1]["key"] = OUTSIDER.toStdString();
        open({ "signers12" });
        QVERIFY(text("lblReviewStatus").contains("not one of the co-signers of this address (" + OUTSIDER + ")"));
        QVERIFY(!shown("tblOutputs"));
        QVERIFY(!button("btnSend")->isEnabled());
    }

    void fewerThanK() {
        open({ "signer1" });
        QVERIFY(!button("btnSend")->isEnabled());
        QVERIFY(text("lblSendHint").contains("1 more signatures are needed"));
        // An invalid signature does not count
        click("btnClose");
        open({ "signer2-bad-signature" });
        QCOMPARE(text("lblProgress"), QString("0 of 3 signed (2 needed)"));
        QVERIFY(column("tblSigners", 1)[1].contains("NOT VALID"));
        QVERIFY(text("lblSendHint").contains("2 more signatures are needed"));
        // The node has the last word
        click("btnClose");
        open({ "signers12" });
        node->errors[Rpc::FINALIZE] = ms("error-incomplete");
        click("btnSend");
        QVERIFY(text("lblReviewStatus").contains("not enough signatures yet. Nothing was sent"));
    }

    void combineRefusedByNode() {
        for (const char* e : { "container-mismatch", "signature-invalid", "container-malformed" }) {
            node->errors[Rpc::COMBINE] = ms(QString("error-") + e);
            open({ "signer1", "signer2" });
            QVERIFY(text("lblReviewStatus").contains("signer2.ypmt was not taken"));
            QCOMPARE(text("lblProgress"), QString("1 of 3 signed (2 needed)"));
            click("btnClose");
        }
    }

    void combinedFileIsAnother_data() {
        QTest::addColumn<QString>("name");
        for (const char* n : { "signer2-changed-amount", "signer1", "signer3" }) QTest::newRow(n) << n;
    }
    void combinedFileIsAnother() {
        QFETCH(QString, name);
        node->results[Rpc::COMBINE]["container"] = ms("containers")[name.toStdString()];
        open({ "signer1", "signer2" });
        QVERIFY(text("lblReviewStatus").contains("The open payment is unchanged"));
        QCOMPARE(text("lblProgress"), QString("1 of 3 signed (2 needed)"));
    }

    void notAPaymentFile() {
        toOpen = { file("photo.ypmt", QByteArray("\xff\xd8 not base64")) };
        click("btnOpen");
        QVERIFY(text("lblReviewStatus").contains("photo.ypmt was not taken. This is not a payment file"));
        toOpen = { file("huge.ypmt", QByteArray(Rpc::MAX_CONTAINER_TEXT + 3, 'A')) };
        const int before = node->count(Rpc::DECODE);
        click("btnOpen");
        QVERIFY(text("lblReviewStatus").contains("too large"));
        QCOMPARE(node->count(Rpc::DECODE), before);
    }

    void pasteAndCopy() {
        QGuiApplication::clipboard()->setText(" " + container("signer2") + "\n");
        click("btnPaste");
        reviewIsRight("1 of 3 signed (2 needed)");
        QGuiApplication::clipboard()->clear();
        click("btnCopyTx");
        QCOMPARE(QGuiApplication::clipboard()->text(), container("signer2"));
    }

    void sendNotConfirmedByNode() {
        open({ "signers12" });
        node->results[Rpc::FINALIZE]["sent"] = false;
        click("btnSend");
        QVERIFY(text("lblReviewStatus").contains("did not confirm"));
        QVERIFY(!text("lblReviewStatus").contains("Sent."));
        node->errors[Rpc::FINALIZE] = { {"code", 0}, {"message", "Connection closed"} };
        click("btnSend");
        QVERIFY(text("lblReviewStatus").contains("It is not known whether the payment was sent"));
    }

    // The payment that is signed is the one on the screen
    void oneThingAtATime() {
        open({ "unsigned" });
        button("btnSign")->click();
        for (const char* b : { "btnSign", "btnSend", "btnOpen", "btnPaste", "btnSaveTx", "btnRecheck", "btnNewPayment" }) QVERIFY2(!button(b)->isEnabled(), b);
        answer = true;
        button("btnClose")->click();
        node->settle();                                     // the answer comes after it was closed
        QVERIFY(!shown("tblOutputs"));
        QVERIFY(text("lblReviewStatus").isEmpty());
        QVERIFY(button("btnOpen")->isEnabled());
    }

    // A connection that comes back: the open payment stays, and is checked before it can be signed
    void newConnection() {
        click("btnMyKey");
        open({ "unsigned" });
        click("btnSign");
        tab->onConnected();
        QVERIFY(shown("tblOutputs"));
        QVERIFY(!button("btnSign")->isEnabled());
        QVERIFY(text("lblSendHint").contains("connection to the node is new"));
        QCOMPARE(column("tblKeys", 0), QStringList({ KEY1 }));
        list();
        QVERIFY(text("lblSignHint").contains("This wallet has signed"));
        // Another node, which describes it in another way
        node->decodes[container("signer1")] = ms("decode-signer2-changed-recipient");
        tab->onConnected();
        list();
        QVERIFY(text("lblReviewStatus").contains("a recipient is different"));
        QVERIFY(!shown("tblOutputs"));
    }

    // The account file is loaded after the payment: its co-signers count from then on
    void accountComesLater() {
        const json rows = node->results[Rpc::LIST];
        node->results[Rpc::LIST] = json::array();
        list();
        node->decodes[container("signers12")]["signers"][1]["key"] = OUTSIDER.toStdString();
        open({ "signers12" });
        QVERIFY(button("btnSend")->isEnabled());        // the node judges the signatures
        node->results[Rpc::LIST] = rows;
        list();
        for (const char* l : { "lblSignHint", "lblSendHint" }) QVERIFY(text(l).contains("not one of the co-signers"));
        QVERIFY(!button("btnSend")->isEnabled());
        QVERIFY(!button("btnSign")->isEnabled());
    }

    // ── 6. The list ───────────────────────────────────────────────────────────────────────

    void accounts() {
        QCOMPARE(column("tblAccounts", 0), QStringList({ "Club money", "(no name)" }));
        QCOMPARE(column("tblAccounts", 1), QStringList({ "2 of 3", "1 of 2" }));
        QCOMPARE(column("tblAccounts", 2), QStringList({ "1.00000000 YEC", "0.50000000 YEC" }));
        QCOMPARE(column("tblAccounts", 3), QStringList({ "0.25000000 YEC", "0.00000000 YEC" }));
        QCOMPARE(column("tblAccounts", 5), QStringList({ "1", "none (watch only)" }));
        QCOMPARE(column("tblAccounts", 6)[0], SHARED);
        QVERIFY(text("lblSum").contains("1.50000000 YEC"));
        QVERIFY(text("lblSum").contains("not part of your spendable balance"));
        QVERIFY(!button("btnSaveAccount")->isEnabled());
        get<QTableWidget>("tblAccounts")->setCurrentCell(0, 0);
        toSave = dir.filePath("again.json");
        click("btnSaveAccount");
        QCOMPARE(json::parse(contents(toSave).toStdString()), ms("create")["record"]);
        // A later refresh keeps the selection
        list();
        QCOMPARE(get<QTableWidget>("tblAccounts")->currentRow(), 0);
    }

    void listFails() {
        node->errors[Rpc::LIST] = { {"code", -28}, {"message", "Loading block index..."} };
        list();
        QCOMPARE(tab->accounts().size(), 2);
        QVERIFY(text("lblListStatus").contains("could not be read again"));
        node->errors.clear();
        node->results[Rpc::LIST][0]["balance"] = "1.0";     // not the contract's form
        list();
        QCOMPARE(tab->accounts().size(), 2);
        QVERIFY(text("lblListStatus").contains("does not understand"));
        // A new connection forgets them
        node->results[Rpc::LIST] = json::array();
        tab->onConnected();
        list();
        QCOMPARE(tab->accounts().size(), 0);
        QVERIFY(text("lblSum").contains("has no shared address"));
    }

    // The account that is paid from never changes by itself
    void chosenAccountGoes() {
        auto* box = get<QComboBox>("cmbAccount");
        box->setCurrentIndex(1);
        QVERIFY(text("lblFromBalance").contains("0.50000000"));
        node->results[Rpc::LIST].erase(1);
        list();
        QCOMPARE(box->currentIndex(), -1);
        QVERIFY(!button("btnNewPayment")->isEnabled());
    }

    // ── 7. When it is shown ───────────────────────────────────────────────────────────────

    void whenShown() {
        MultisigTab t;
        FeatureGate g;
        FakeNode n;
        n.results[Rpc::LIST] = json::array();
        t.setTransport(n.transport());
        QVERIFY(!t.shouldShow().has_value());
        t.setFeatureGate(&g);
        QVERIFY(!t.shouldShow().has_value());
        t.refresh();
        QCOMPARE(n.calls.size(), 0);                        // the network is not known yet

        // Not set, and no account; then an account
        json none = fixture("blockchaininfo/beta7-regtest-in-use");
        none["pqfeatures"].erase("multisig");
        QVERIFY(g.applyBlockchainInfo(none));
        t.refresh(); n.settle();
        QCOMPARE(t.shouldShow(), std::optional<bool>(false));
        n.results[Rpc::LIST] = ms("list");
        QSignalSpy changed(&t, &MultisigTab::shownChanged);
        t.refresh(); n.settle();
        QCOMPARE(t.shouldShow(), std::optional<bool>(true));
        QVERIFY(changed.count() > 0);
        QVERIFY(!t.findChild<QPushButton*>("btnMyKey")->isEnabled());

        // Scheduled: shown with the height, and nothing can be made
        n.results[Rpc::LIST] = json::array();
        t.refresh(); n.settle();
        QVERIFY(g.applyBlockchainInfo(fixture("blockchaininfo/beta7-regtest-before-use")));
        QCOMPARE(g.state(FeatureGate::MULTISIG), FeatureGate::State::Scheduled);
        QCOMPARE(t.shouldShow(), std::optional<bool>(true));
        QVERIFY(t.findChild<QLabel*>("lblBanner")->text().contains("Shared addresses start at height 310"));
        for (const char* b : { "btnMyKey", "btnMake", "btnLoadRecord", "btnNewPayment", "btnSign", "btnSend" }) QVERIFY2(!t.findChild<QPushButton*>(b)->isEnabled(), b);

        QVERIFY(g.applyBlockchainInfo(fixture("blockchaininfo/beta7-regtest-in-use")));
        QCOMPARE(t.shouldShow(), std::optional<bool>(true));
        QVERIFY(t.findChild<QLabel*>("lblBanner")->isHidden());
        QVERIFY(t.findChild<QPushButton*>("btnMyKey")->isEnabled());
    }

    // A node before beta7: asked once for each connection
    void olderNode() {
        node->calls.clear();
        node->results.clear();
        tab->onConnected();
        list(); list(); list();
        QCOMPARE(node->count(Rpc::LIST), 1);
        QVERIFY(text("lblBanner").contains("6.25.0-beta7"));
        QVERIFY(!button("btnMyKey")->isEnabled());
        tab->onConnected();
        list();
        QCOMPARE(node->count(Rpc::LIST), 2);
    }

    // ── The rest ──────────────────────────────────────────────────────────────────────────

    // Names and errors come from others: shown as they are, not as HTML
    void noHtml() {
        node->results[Rpc::LIST][0]["label"] = "<b>x</b>";
        list();
        open({ "unsigned" });
        QVERIFY(text("lblSource").contains("<b>x</b>"));
        for (QLabel* l : tab->findChildren<QLabel*>())
            if (!l->objectName().startsWith("qt_")) QVERIFY2(l->textFormat() == Qt::PlainText, qPrintable(l->objectName()));
    }

    void clientAnswersOnce() {
        Client c;
        int ok = 0, failed = 0;
        QString why;
        Client::Ok late;
        c.setTransport([&](const QString&, const json&, Client::Ok o, Client::Failed) { late = o; });
        c.call("x", json::array(), [&](const json&) { ++ok; }, [&](const QString& m, int code) { ++failed; why = explain(m, code); }, 20);
        QTRY_COMPARE_WITH_TIMEOUT(failed, 1, 2000);
        QVERIFY(why.contains("no answer yet"));
        late(json());
        QCOMPARE(ok, 0);
        c.call("x", json::array(), [&](const json&) { ++ok; }, [&](const QString&, int) { ++failed; }, 20);
        late(json()); late(json());
        QTest::qWait(60);
        QCOMPARE(ok, 1); QCOMPARE(failed, 1);
        Client none;
        none.call("x", json::array(), nullptr, [&](const QString&, int code) { QCOMPARE(code, 0); ++failed; });
        QCOMPARE(failed, 2);
    }

    void overHttp() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        QByteArray got, status = "200 OK";
        json reply = { {"result", ms("newkey")}, {"error", nullptr}, {"id", "multisig"} };
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
            auto* s = server.nextPendingConnection();
            QObject::connect(s, &QTcpSocket::readyRead, s, [&, s]() {
                got += s->readAll();
                if (!got.endsWith("}")) return;
                const QByteArray out = QByteArray::fromStdString(reply.dump());
                s->write("HTTP/1.1 " + status + "\r\nConnection: close\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\n\r\n" + out);
                s->disconnectFromHost();
            });
        });
        auto* request = new QNetworkRequest(QUrl(QString("http://127.0.0.1:%1/").arg(server.serverPort())));
        request->setHeader(QNetworkRequest::ContentTypeHeader, "text/plain");
        Connection conn(nullptr, new QNetworkAccessManager(), request, std::make_shared<ConnectionConfig>());
        conn.nodeVersion = 6250050;
        Connection* current = &conn;
        Client c;
        c.setTransport(Client::overConnection([&]() { return current; }));

        json result;
        QString why;
        int code = 1, done = 0;
        auto ok = [&](const json& r) { result = r; ++done; };
        auto failed = [&](const QString& m, int k) { why = m; code = k; ++done; };
        c.call(Rpc::NEWKEY, json::array(), ok, failed);
        QTRY_COMPARE(done, 1);
        QCOMPARE(result, ms("newkey"));
        const json sent = json::parse(got.mid(got.indexOf("\r\n\r\n") + 4).toStdString());
        QCOMPARE(sent["method"], json(Rpc::NEWKEY));
        QCOMPARE(sent["params"], json::array());

        got.clear(); status = "500 Internal Server Error";
        reply = { {"result", nullptr}, {"error", ms("error-expired")}, {"id", "multisig"} };
        c.call(Rpc::SIGN, json::array({ "x" }), ok, failed);
        QTRY_COMPARE(done, 2);
        QCOMPARE(why, QString("pqmultisig-expired"));
        QCOMPARE(code, -8);

        conn.syncRescanInFlight = true;         // Connection would drop the call without a word
        c.call(Rpc::SIGN, json::array({ "x" }), ok, failed);
        QCOMPARE(done, 3); QCOMPARE(code, 0);
        QVERIFY(why.contains("rescanning"));
        current = nullptr;
        c.call(Rpc::SIGN, json::array({ "x" }), ok, failed);
        QCOMPARE(done, 4); QCOMPARE(code, 0);
    }

private:
    // An address of these 3 version bytes over a fixed hash
    static QString pq(const char* version) {
        QByteArray d = QByteArray::fromHex(version) + QByteArray(32, '\x5a');
        auto sha = [](const QByteArray& x) { return QCryptographicHash::hash(x, QCryptographicHash::Sha256); };
        d += sha(sha(d)).left(4);
        static const char B58[] = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
        QString out;
        while (!d.isEmpty()) {                  // divide by 58; the version is never 0
            int rest = 0;
            QByteArray q;
            for (char c : d) {
                rest = rest * 256 + uchar(c);
                if (!q.isEmpty() || rest / 58) q.append(char(rest / 58));
                rest %= 58;
            }
            out.prepend(QChar(B58[rest]));
            d = q;
        }
        return out;
    }

    // Everything a co-signer has to see of the fixtures' payment
    void reviewIsRight(const char* progress) {
        for (const char* w : { "tblOutputs", "tblInputs", "tblSigners", "lblFee", "lblExpiry", "lblAmounts", "lblProgress", "lblTotal", "lblSource" }) QVERIFY2(shown(w), w);
        QCOMPARE(column("tblOutputs", 0), QStringList({ "Recipient", "Change, back to the shared address" }));
        QCOMPARE(column("tblOutputs", 1), QStringList({ RECIPIENT, SHARED }));
        QCOMPARE(column("tblOutputs", 2), QStringList({ "0.30000000 YEC", "0.69966485 YEC" }));
        QCOMPARE(column("tblInputs", 1), QStringList({ "0.60000000 YEC", "0.40000000 YEC" }));
        QCOMPARE(column("tblInputs", 0)[1], str(ms("decode-unsigned")["inputs"][1]["txid"]) + ":1");
        QCOMPARE(text("lblFee"), QString("0.00033515 YEC"));
        QVERIFY(text("lblTotal").startsWith("0.30000000 YEC to 1 recipient(s)"));
        QVERIFY(text("lblExpiry").startsWith("at height 1462 (1153 blocks left, about 24 hours"));
        QVERIFY(text("lblAmounts").startsWith("checked"));
        QVERIFY(text("lblSource").contains(SHARED + " (2 of 3)"));
        QCOMPARE(text("lblProgress"), QString(progress));
    }
};

QTEST_MAIN(MultisigTest)
#include "multisig_test.moc"
