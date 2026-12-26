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
#include "controller.h"
#include "featuregate.h"
#include "multisig.h"
#include "multisigrpc.h"
#include "multisigtab.h"
#include "settings.h"
#include "zcashdrpc.h"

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
        results[Rpc::TIP] = 309;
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

#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
// QSaveFile puts its file in place with rename(). With `spoil` set, the disk then holds something else
// than what was written, and only reading the file again can tell.
static bool spoil = false;
extern "C" int rename(const char* from, const char* to) noexcept {
    const int r = int(syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 0));
    if (r == 0 && spoil && truncate(to, 5) != 0) return -1;
    return r;
}
#endif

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
    json& decoded(const char* name) { return node->decodes[container(name)]; }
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

    // The Balance tab's post-quantum line: Falcon multisig coins count, but are named as needing co-signers
    void pqBalanceLine() {
        const json own = { {"transparent", "3.00"}, {"transparent_pq", "1.25"} };
        const QString t = Controller::pqBalanceText(own, 500000000);
        QVERIFY2(t.contains("6.25"), qPrintable(t));
        QVERIFY(t.contains("of which 5.00") || t.contains("of which 5 "));
        QVERIFY(t.contains("needs co-signers, not in the spendable total"));
        QVERIFY(!Controller::pqBalanceText(own, 0).contains("shared"));
        QVERIFY(Controller::pqBalanceText(own, 0).contains("1.25"));
        QVERIFY(Controller::pqBalanceText(json{ {"transparent", "3.00"} }, 500000000).isEmpty());
    }

    // A watch-only post-quantum coin that is not at a shared address of this wallet is not labelled shared:
    // the shared part is the sum of the tab's own list, whatever else z_gettotalbalance 0 true would count
    void pqBalanceSharedOnlyFromTheList() {
        Account a, b;
        a.record.address = SHARED; a.balance = 200000000; a.unconfirmed = 50000000;
        b.record.address = "rqk" + QString(50, 'B'); b.balance = 100000000;
        QCOMPARE(Controller::sharedBalance({ a, b }), qint64(350000000));
        QCOMPARE(Controller::sharedBalance({}), qint64(0));
        // Own post-quantum 1.25, a further 7 YEC watch-only post-quantum key that is no shared address of this
        // wallet (z_gettotalbalance 0 true would count it): the line shows 1.25 + 3.5 and names only 3.5 as shared
        const json own = { {"transparent", "3.00"}, {"transparent_pq", "1.25"} };
        const QString t = Controller::pqBalanceText(own, Controller::sharedBalance({ a, b }));
        QVERIFY2(t.contains(Settings::getZECDisplayFormat(4.75)), qPrintable(t));
        QVERIFY(t.contains("of which " + Settings::getZECDisplayFormat(3.5) + " on shared addresses"));
        QVERIFY(!t.contains(Settings::getZECDisplayFormat(11.75)) && !t.contains(Settings::getZECDisplayFormat(10.5)));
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
        // Every 8-decimal amount is read exactly (0.29 * 1e8 is 28999999.999999996 as a double) ...
        for (const char* good : { "0.00000001", "0.29", "0.57", "1.15", "4.35", "0.12345678", "1234567.89012345", "20999999.99999998", "20999999.99999999", "21000000" }) {
            const auto zat = zatOf(json::parse(good));
            QVERIFY2(zat && zat == parseAmount(good), good);
        }
        // ... and more decimals are refused, not rounded
        for (const char* bad : { "1.123456789", "0.000000004", "0.000000009", "1e-9", "0.123456785", "1.000000001", "21000000.00000001" })
            QVERIFY2(!zatOf(json::parse(bad)), bad);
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
        row("k as text",       [](json& r) { r["k"] = "2"; },                   "damaged");
        row("k 2.0",           [](json& r) { r["k"] = 2.0; },                   "damaged");
        row("k -1",            [](json& r) { r["k"] = -1; },                    "damaged");
        row("k 2^32 + 2",      [](json& r) { r["k"] = 4294967298LL; },          "damaged");
        row("k 4 of 3",        [](json& r) { r["k"] = 4; },                     "number of co-signers");
        // No address belongs to these two, so an empty one must not count as the right one
        row("k 4 of 3, no address", [](json& r) { r["k"] = 4; r["address"] = ""; }, "number of co-signers");
        row("17 keys",         [](json& r) { r = record(2, 17); },              "number of co-signers");
        row("6 of 16",         [](json& r) { r = record(6, 16); },              "number of co-signers");
        row("1 of 1",          [](json& r) { r = record(1, 1); },               "number of co-signers");
        row("brackets in a text", [](json& r) { r["network"] = "\"[[[{{{"; },   "another network");
        const QByteArray good = QByteArray::fromStdString(ms("create")["record"].dump());
        QTest::newRow("k twice")          << QByteArray(good).replace("\"k\":2", "\"k\":1,\"k\":2") << "a field is there twice";
        QTest::newRow("k twice, escaped") << QByteArray(good).replace("\"k\":2", "\"\\u006b\":1,\"k\":2") << "a field is there twice";
        QTest::newRow("too large")        << good + QByteArray(65536, ' ') << "too large";
        QTest::newRow("60,000 lists")     << QByteArray(60000, '[') << "not an account file";
        QTest::newRow("12,000 objects")   << QByteArray("{\"a\":").repeated(12000 - 1) << "not an account file";
        QTest::newRow("nested after a \\") << "{\"type\":\"\\\\\",\"x\":" + QByteArray(60000, '[') << "not an account file";
        QTest::newRow("nested after a \"") << "{\"type\":\"\\\"\",\"x\":" + QByteArray(60000, '[') << "not an account file";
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

    // The largest that a wallet makes
    void accountFileTaken() {
        for (const auto& [k, n] : { std::pair(5, 16), std::pair(1, 2) }) {
            QString why;
            const auto r = Record::fromFile(QByteArray::fromStdString(record(k, n).dump()), "regtest", &why);
            QVERIFY2(r && r->k == k && r->n == n, qPrintable(why));
        }
    }

    void vectorPolicies_data() {
        QTest::addColumn<QString>("row");
        const json rows = ms("vectors")["policies"];
        for (const json& p : rows) QTest::newRow(p["name"].get<std::string>().c_str()) << QString::fromStdString(p.dump());
    }
    void vectorPolicies() {
        QFETCH(QString, row);
        const json p = json::parse(row.toStdString());
        for (const auto& [network, version] : { std::pair("main", "4ddd04"), std::pair("test", "4f6519"), std::pair("regtest", "4c54ef") }) {
            QStringList keys;
            for (const json& h : p["keyhashes"]) keys << pq(version, QByteArray::fromHex(str(h).toLatin1()));
            const QString address = str(p["addresses"][network]);
            QCOMPARE(sharedAddress(network, p["k"], keys), address);
            QCOMPARE(decodeAddress(address).kind, Address::Shared);
            QCOMPARE(decodeAddress(address).network, QString(network));
            Record r;
            r.network = network; r.address = address; r.k = p["k"]; r.n = p["n"]; r.keys = policyOrder(keys);
            QString why;
            QCOMPARE(Record::fromFile(r.toFile(), network, &why).has_value(), p["create_error"] == "");
        }
    }

    void vectorRecords_data() {
        QTest::addColumn<QString>("row");
        const json rows = ms("vectors")["records"];
        for (const json& r : rows) QTest::newRow(r["name"].get<std::string>().c_str()) << QString::fromStdString(r.dump());
    }
    void vectorRecords() {
        QFETCH(QString, row);
        const json r = json::parse(row.toStdString());
        QString why;
        const auto got = Record::fromFile(QByteArray::fromStdString(r["record"].dump()), str(r["network"]), &why);
        QVERIFY2(got.has_value() == (r["error"] == ""), qPrintable(why));
        QCOMPARE(why.isEmpty(), got.has_value());
    }

    void vectorInvalidAddresses() {
        const json rows = ms("vectors")["invalid_addresses"];
        QCOMPARE(rows.size(), size_t(18));
        for (const json& r : rows) {
            const Address a = decodeAddress(str(r["address"]));
            QVERIFY2(a.kind != Address::Shared || a.network != str(r["network"]), r.dump().c_str());
        }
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
        QVERIFY(text("lblJoinStatus").contains("watch only: none of its keys was found"));     // the node may not have searched
        QVERIFY(text("lblJoinStatus").contains("unlock it and add the file again"));
        QVERIFY(!text("lblJoinStatus").contains("holds none"));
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
        for (int code : { -4, -5, -8 }) {
            node->errors[Rpc::GETKEY] = { {"code", code}, {"message", "not in this wallet"} };
            click("btnLoadRecord");
            QCOMPARE(button("btnJoin")->text(), QString("Add as watch only"));
            QVERIFY(button("btnJoin")->isEnabled());
        }
        click("btnClearKeys");
        addKey(KEY1);
        QCOMPARE(column("tblKeys", 1), QStringList({ "another co-signer" }));
        // These say nothing about the key: an internal error, a node that starts, any other one
        for (int code : { -32603, -28, -1 }) {
            node->errors[Rpc::GETKEY] = { {"code", code}, {"message", "something"} };
            click("btnLoadRecord");
            QVERIFY2(!button("btnJoin")->isEnabled(), qPrintable(QString::number(code)));
            click("btnClearKeys");
            addKey(KEY1);
            QCOMPARE(column("tblKeys", 1), QStringList({ "not known" }));
        }
    }

    // Who holds a key is what the connected node says: not the one before
    void holderAfterANewConnection() {
        addKey(KEY1);
        addKey(KEY2);
        QCOMPARE(column("tblKeys", 1), QStringList({ "this wallet", "another co-signer" }));
        // Another wallet, which holds the other key
        node->holders.clear();
        node->holders[KEY2] = ms("getkey");
        node->holders[KEY2]["address"] = KEY2.toStdString();
        const int before = node->count(Rpc::GETKEY);
        tab->onConnected();
        QCOMPARE(column("tblKeys", 1), QStringList({ "not checked yet", "not checked yet" }));
        list();
        QCOMPARE(column("tblKeys", 1), QStringList({ "another co-signer", "this wallet" }));
        list();
        QCOMPARE(node->count(Rpc::GETKEY), before + 2);         // once for each connection
        // An answer that is still on its way when the connection changes
        for (bool held : { true, false }) {
            click("btnClearKeys");
            if (held) node->holders[KEY1] = ms("getkey");
            else node->holders.remove(KEY1);
            get<QLineEdit>("txtKey")->setText(KEY1);
            button("btnAddKey")->click();
            const auto late = node->pending.takeFirst();
            if (held) node->holders.remove(KEY1);
            else node->holders[KEY1] = ms("getkey");
            tab->onConnected();
            late();
            QCOMPARE(column("tblKeys", 1), QStringList({ "not checked yet" }));
            list();
            QCOMPARE(column("tblKeys", 1), QStringList({ held ? "another co-signer" : "this wallet" }));
        }
    }
    // "My key" of the wallet before is not the key of this one
    void myKeyAfterANewConnection() {
        click("btnMyKey");
        tab->onConnected();
        list();
        QCOMPARE(get<QLineEdit>("txtMyKey")->text(), KEY1);
        QCOMPARE(column("tblKeys", 1), QStringList({ "this wallet" }));
        node->holders.clear();
        tab->onConnected();
        list();
        QVERIFY(get<QLineEdit>("txtMyKey")->text().isEmpty());
        QCOMPARE(column("tblKeys", 1), QStringList({ "another co-signer" }));
        QVERIFY(button("btnMyKey")->isEnabled());
    }

    // "This wallet" needs an answer about this very key
    void getkeyAnswersAnother() {
        toOpen = { file("account.json", QByteArray::fromStdString(ms("create")["record"].dump())) };
        json other = ms("getkey");
        other["address"] = OUTSIDER.toStdString();
        for (const json& reply : { json(), json::object(), json(true), json::array({ KEY1.toStdString() }), other }) {
            node->holders[KEY1] = reply;
            click("btnLoadRecord");
            QVERIFY2(!button("btnJoin")->isEnabled(), reply.dump().c_str());
            QVERIFY(text("lblJoinStatus").contains("did not answer whether this wallet holds " + KEY1));
            click("btnClearKeys");
            addKey(KEY1);
            QCOMPARE(column("tblKeys", 1), QStringList({ "not known" }));
        }
    }

    // The node answers for another address, or claims a key that is not one of the co-signers
    void importAnswersAnother_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QString>("value");
        QTest::newRow("address")       << "address" << "\"rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6\"";
        QTest::newRow("mykeys")        << "mykeys"  << "[\"" + OUTSIDER + "\"]";
        QTest::newRow("mykeys 1")      << "mykeys"  << "1";
        QTest::newRow("mykeys null")   << "mykeys"  << "null";
        QTest::newRow("mykeys true")   << "mykeys"  << "true";
        QTest::newRow("mykeys [1]")    << "mykeys"  << "[1]";
        QTest::newRow("k")             << "k"       << "1";
        QTest::newRow("k null")        << "k"       << "null";
        QTest::newRow("n")             << "n"       << "4";
    }
    void importAnswersAnother() {
        QFETCH(QString, field);
        QFETCH(QString, value);
        node->results[Rpc::IMPORT][field.toStdString()] = json::parse(value.toStdString());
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
        // A new connection while it runs: its answer is not waited for, and the busy state ends once
        node->errors.clear();
        click("btnLoadRecord");
        get<QCheckBox>("chkRescan")->setChecked(true);
        button("btnJoin")->click();
        QCOMPARE(began.count(), 3); QCOMPARE(ended.count(), 2);
        tab->onConnected();
        QCOMPARE(ended.count(), 3);
        node->settle();
        QCOMPARE(began.count(), 3); QCOMPARE(ended.count(), 3);
        // Refused before it was on its way: neither
        list();
        click("btnLoadRecord");
        get<QCheckBox>("chkRescan")->setChecked(true);
        tab->setTransport(Client::Transport());
        click("btnJoin");
        QVERIFY(text("lblJoinStatus").contains("was not added"));
        QCOMPARE(began.count(), 3); QCOMPARE(ended.count(), 3);
    }

    // The connection changes while the save dialog is open: nothing is saved or added for the address that is gone
    void createConnectionChangesInTheDialog() {
        for (const QString& k : { KEY1, KEY2, KEY3 }) addKey(k);
        click("btnMake");
        const QString path = dir.filePath("gone.json");
        tab->saveFn = [&](const QString&, const QString&, const QString&) { tab->onConnected(); list(); return path; };
        click("btnSaveRecord");
        QVERIFY(text("lblCreateStatus").contains("Nothing was saved"));
        QVERIFY(!QFile::exists(path));
        QCOMPARE(node->count(Rpc::IMPORT), 0);
        QVERIFY(!shown("txtAddress"));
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
        QTest::addColumn<bool>("isSigned");
        for (const char* n : { "signer2-changed-amount", "signer2-changed-recipient" }) QTest::newRow(n) << n << false;
        QTest::newRow("signed") << "signer2" << true;
        QTest::newRow("another shared address") << "address" << false;
        QTest::newRow("no change, but another recipient") << "unmarked" << false;
        QTest::newRow("the change is not marked") << "unmarked change" << false;
    }
    void newPaymentIsAnother() {
        QFETCH(QString, name);
        QFETCH(bool, isSigned);
        json d = ms("decode-unsigned");
        if (name.startsWith("signer2")) d = ms("decode-" + name);
        else if (name == "address") {               // the other account of this wallet
            d["address"] = d["outputs"][1]["address"] = ms("list")[1]["address"];
            d["k"] = d["need"] = 1;
            d["n"] = 2;
        } else {
            if (name == "unmarked") d["outputs"][1]["address"] = OUTSIDER.toStdString();
            d["outputs"][1]["ismultisigchange"] = false;
        }
        if (!isSigned) { d["signers"] = json::array(); d["have"] = 0; }     // so that not the signature gives it away
        decoded("unsigned") = d;
        newTxSays(d);
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("another payment than the one you entered"));
        QVERIFY(!shown("tblOutputs"));
    }
    void newPaymentWithAnExtraOutput() {
        json& d = node->decodes[container("unsigned")];
        d["outputs"][1]["amount"] = 0.5;
        d["outputs"].push_back({ {"address", OUTSIDER.toStdString()}, {"amount", 0.19966485}, {"ismultisigchange", false} });
        newTxSays(d);
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("another payment than the one you entered"));
        QVERIFY(!shown("tblOutputs"));
    }
    void newPaymentFeeFromAnotherAmount() {
        get<QCheckBox>("chkSubtractFee")->setChecked(true);
        payTo(0, RECIPIENT, "0.5");             // the node's payment gives 0.3
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("another payment than the one you entered"));
        QVERIFY(!shown("tblOutputs"));
    }

    // What pqmultisig_newtx says beside its file is what the file does
    void newPaymentSaysTwoThings_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QString>("value");         // empty: the field is missing
        QTest::newRow("fee")           << "fee"          << "0.7";
        QTest::newRow("no fee")        << "fee"          << "";
        QTest::newRow("change")        << "change"       << "0.5";
        QTest::newRow("no change")     << "change"       << "";
        QTest::newRow("expiry")        << "expiryheight" << "1461";
        QTest::newRow("no expiry")     << "expiryheight" << "";
        QTest::newRow("inputs")        << "inputs"       << "[]";
        QTest::newRow("odd input")     << "inputs"       << "[1]";
        QTest::newRow("no inputs")     << "inputs"       << "";
    }
    void newPaymentSaysTwoThings() {
        QFETCH(QString, field);
        QFETCH(QString, value);
        json& n = node->results[Rpc::NEWTX];
        if (value.isEmpty()) n.erase(field.toStdString());
        else n[field.toStdString()] = json::parse(value.toStdString());
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("two different things"));
        QVERIFY(!shown("tblOutputs"));
    }
    void newPaymentInputs() {
        json& inputs = node->results[Rpc::NEWTX]["inputs"];
        std::swap(inputs[0], inputs[1]);            // another order is no difference
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(shown("tblOutputs"));
        click("btnClose");
        inputs[0]["vout"] = 7;
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("two different things"));
    }
    // The file drops the change into the fee, and newtx said otherwise
    void newPaymentDropsTheChange() {
        json& d = decoded("unsigned");
        d["outputs"].erase(1);
        d["fee"] = 0.7;
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblPayStatus").contains("two different things"));
        QVERIFY(!shown("tblOutputs"));
    }

    // To the shared address itself, which puts many small coins together. The node marks such a recipient as change
    // too, by its address, or it marks only the real change.
    void payToSelf_data() {
        QTest::addColumn<QString>("payees");        // amounts to: self, and the recipient of the fixture
        QTest::addColumn<bool>("subtract");
        QTest::addColumn<QString>("outputs");       // self, unless there is an r; an m is marked, a u is not
        QTest::addColumn<QString>("change");        // what newtx says
        QTest::addColumn<bool>("taken");
        QTest::newRow("all of it, one output")              << "1"            << true  << "0.99966485m"                       << "0"          << true;
        QTest::newRow("all of it, not marked")              << "1"            << true  << "0.99966485u"                       << "0"          << true;
        QTest::newRow("a part, and the change")             << "0.3"          << false << "0.3m 0.69966485m"                  << "0.69966485" << true;
        QTest::newRow("a part, the change first")           << "0.3"          << false << "0.69966485m 0.3m"                  << "0.69966485" << true;
        QTest::newRow("a part, only the change marked")     << "0.3"          << false << "0.3u 0.69966485m"                  << "0.69966485" << true;
        QTest::newRow("and to another one")                 << "0.3 r0.2"     << false << "0.3m 0.2r 0.49966485m"             << "0.49966485" << true;
        QTest::newRow("the change has the same amount")     << "0.4 r0.19966485" << false << "0.4m 0.19966485r 0.4u"          << "0.4"        << true;
        // The rest is as strict as for every other payment
        QTest::newRow("says the sum")                       << "0.3"          << false << "0.3m 0.69966485m"                  << "0.99966485" << false;
        QTest::newRow("says the part")                      << "0.3"          << false << "0.3m 0.69966485m"                  << "0.3"        << false;
        QTest::newRow("says no change")                     << "0.3"          << false << "0.3m 0.69966485m"                  << "0"          << false;
        QTest::newRow("says a change, one output")          << "1"            << true  << "0.99966485m"                       << "0.99966485" << false;
        QTest::newRow("a third output to it")               << "0.3"          << false << "0.3m 0.4m 0.29966485m"             << "0.69966485" << false;
        QTest::newRow("another amount")                     << "0.3"          << false << "0.4m 0.59966485m"                  << "0.59966485" << false;
        QTest::newRow("the change is not marked")           << "0.3"          << false << "0.3m 0.69966485u"                  << "0.69966485" << false;
        QTest::newRow("another one is paid")                << "0.3"          << false << "0.3m 0.69966485r"                  << "0"          << false;
    }
    void payToSelf() {
        QFETCH(QString, payees);
        QFETCH(bool, subtract);
        QFETCH(QString, outputs);
        QFETCH(QString, change);
        QFETCH(bool, taken);
        json& d = decoded("unsigned");
        d["outputs"] = json::array();
        QStringList amounts, addresses;
        for (QString o : outputs.split(' ')) {
            const QChar kind = o.back();
            o.chop(1);
            addresses << (kind == 'r' ? RECIPIENT : SHARED);
            amounts << formatYec(*parseAmount(o));
            d["outputs"].push_back({ {"address", addresses.last().toStdString()}, {"amount", json::parse(o.toStdString())}, {"ismultisigchange", kind == 'm'} });
        }
        node->results[Rpc::NEWTX]["change"] = json::parse(change.toStdString());
        get<QCheckBox>("chkSubtractFee")->setChecked(subtract);
        int row = 0;
        for (const QString& p : payees.split(' ')) payTo(row++, p.startsWith('r') ? RECIPIENT : SHARED, QString(p).remove('r'));
        click("btnNewPayment");
        QCOMPARE(node->count(Rpc::NEWTX), 1);
        QVERIFY2(shown("tblOutputs") == taken, qPrintable(text("lblPayStatus")));
        QCOMPARE(text("lblPayStatus").contains("discarded, and nothing is signed"), !taken);
        QCOMPARE(button("btnSign")->isEnabled(), taken);
        if (!taken) return;
        // The page shows every output of the very file that goes to the node to be signed
        QCOMPARE(column("tblOutputs", 1), addresses);
        QCOMPARE(column("tblOutputs", 2), amounts);
        click("btnSign");
        QCOMPARE(node->last(Rpc::SIGN), json::array({ container("unsigned").toStdString() }));
        // And the signed file is another payment (the fixture's): refused
        QVERIFY(text("lblReviewStatus").contains("does not fit the payment you checked"));
    }
    void payToSelfSignAndSend() {
        for (const char* n : { "unsigned", "signer1", "signer2", "signers12" }) {
            decoded(n)["outputs"][0]["address"] = SHARED.toStdString();
            decoded(n)["outputs"][0]["ismultisigchange"] = true;
        }
        payTo(0, SHARED, "0.3");
        click("btnNewPayment");
        QVERIFY(text("lblTotal").startsWith("0.00000000 YEC to 0 recipient(s)"));
        click("btnSign");
        QCOMPARE(text("lblProgress"), QString("1 of 3 signed (2 needed)"));
        open({ "signer2" });
        click("btnSend");
        QVERIFY(asked.last().contains("Everything goes back to the shared address"));
        QVERIFY(text("lblReviewStatus").startsWith("Sent. Transaction: "));
    }

    // The chain is at 309 and 1,152 blocks were asked for: 1462 at most
    void newPaymentExpiry_data() {
        QTest::addColumn<int>("height");
        QTest::addColumn<int>("nodeTip");       // -1: no answer
        QTest::addColumn<bool>("taken");
        QTest::newRow("never")                      << 0     << 309 << false;
        QTest::newRow("30 days")                    << 34870 << 309 << false;
        QTest::newRow("one block later")            << 1463  << 309 << false;
        QTest::newRow("past")                       << 309   << 309 << false;
        QTest::newRow("the node is a block ahead")  << 1463  << 310 << true;
        QTest::newRow("not known")                  << 1463  << -1  << false;
        QTest::newRow("sooner, before an upgrade")  << 400   << 309 << true;
    }
    void newPaymentExpiry() {
        QFETCH(int, height);
        QFETCH(int, nodeTip);
        QFETCH(bool, taken);
        json& d = decoded("unsigned");
        d["expiryheight"] = height;
        newTxSays(d);
        node->results[Rpc::TIP] = nodeTip;
        if (nodeTip < 0) node->errors[Rpc::TIP] = ms("error-method-not-found");
        payTo(0, RECIPIENT, "0.3");
        click("btnNewPayment");
        QCOMPARE(shown("tblOutputs"), taken);
        QCOMPARE(text("lblPayStatus").contains("expires at another time than you asked for"), !taken);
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
        for (const char* word : { "", "Checked", "checked?", "mismatch", " checked", "checked ", "checked\n", "\tchecked" }) {
            node->decodes[container("unsigned")]["amounts"] = word;
            click("btnRecheck");
            QVERIFY2(!button("btnSign")->isEnabled(), word);
            QVERIFY2(text("lblAmounts").contains("NOT CHECKED"), word);
        }
        for (const json& odd : { json(), json(true), json(1), json::array({ "checked" }) }) {
            node->decodes[container("unsigned")]["amounts"] = odd;
            click("btnRecheck");
            QVERIFY2(!button("btnSign")->isEnabled(), odd.dump().c_str());
            QVERIFY2(text("lblReviewStatus").contains("not complete"), odd.dump().c_str());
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
        reviewIsRight("0 of 3 signed (2 needed)");          // what was checked before stays, blocked
        QVERIFY(!button("btnSign")->isEnabled());
        QVERIFY(text("lblSignHint").contains("described this payment in another way"));
        // The node refuses to describe it
        node->errors[Rpc::DECODE] = ms("error-amount-mismatch");
        click("btnRecheck");
        QVERIFY(text("lblReviewStatus").contains("false amount"));
        QVERIFY(!button("btnSign")->isEnabled());
        node->errors.clear();
        // Described as before again
        decoded("unsigned") = ms("decode-unsigned");
        list();
        QVERIFY(button("btnSign")->isEnabled());
    }

    // Signatures that are nowhere else survive an answer that does not fit
    void recheckKeepsUnsavedSignatures() {
        open({ "signer1", "signer2" });
        QVERIFY(button("btnSend")->isEnabled());
        decoded("signers12").erase("amounts");
        for (int again : { 1, 2 }) {
            click("btnRecheck");
            QVERIFY(text("lblReviewStatus").contains("not complete"));
            reviewIsRight("2 of 3 signed (2 needed)");
            QVERIFY2(!button("btnSend")->isEnabled(), qPrintable(QString::number(again)));
        }
        toSave = dir.filePath("kept.ypmt");
        click("btnSaveTx");
        QCOMPARE(QString::fromLatin1(contents(toSave)), container("signers12"));
    }

    // The payment is closed while the save dialog is open, or closed and another one opened
    void paymentGoesWhileSaving() {
        for (bool another : { false, true }) {
            open({ "signer1", "signer2" });
            const QString path = dir.filePath("dialog.ypmt");
            QFile::remove(path);
            tab->saveFn = [&](const QString&, const QString&, const QString&) {
                click("btnClose");
                if (another) { open({ "unsigned" }); click("btnSign"); }
                return path;
            };
            click("btnSaveTx");
            QCOMPARE(QString::fromLatin1(contents(path)), container("signers12"));
            QVERIFY(text("lblReviewStatus").contains("It changed while the dialog was open"));
            QCOMPARE(shown("tblOutputs"), another);
            const int before = asked.size();
            click("btnClose");
            QCOMPARE(asked.size(), before + (another ? 1 : 0));     // the other one is not saved
        }
    }

#ifdef Q_OS_LINUX
    // The disk holds something else than what was written
    void filesAreReadAgain() {
        const auto off = qScopeGuard([]() { spoil = false; });
        open({ "signer1", "signer2" });
        toSave = file("spoilt.ypmt", "before");             // there already, so it is replaced with rename()
        spoil = true;
        click("btnSaveTx");
        QCOMPARE(contents(toSave).size(), 5);
        QVERIFY(text("lblReviewStatus").contains("could not be saved"));
        spoil = false;
        click("btnClose");
        QCOMPARE(asked.size(), 1);                          // it does not count as saved
        for (const QString& k : { KEY1, KEY2, KEY3 }) addKey(k);
        click("btnMake");
        toSave = file("spoilt.json", "before");
        spoil = true;
        click("btnSaveRecord");
        QVERIFY(text("lblCreateStatus").contains("could not be saved"));
        QCOMPARE(node->count(Rpc::IMPORT), 0);
        QVERIFY(!shown("txtAddress"));
    }
#endif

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
        QVERIFY(text("lblExpiry").startsWith("never expires\nWARNING"));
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

    // A new signature by a key that is not this wallet's: "Signed" would not be true
    void signedByAnother() {
        open({ "unsigned" });
        node->results[Rpc::SIGN]["container"] = container("signer2").toStdString();
        click("btnSign");
        QVERIFY(text("lblReviewStatus").contains("does not fit the payment you checked"));
        reviewIsRight("0 of 3 signed (2 needed)");
        QVERIFY(button("btnSign")->isEnabled());
    }

    // The review shows the node's description of the signed file, not that of the file before
    void signedFileIsDescribedAnew() {
        open({ "unsigned" });
        decoded("signer1")["amounts"] = "unknown";
        click("btnSign");
        QCOMPARE(text("lblProgress"), QString("1 of 3 signed (2 needed)"));
        QVERIFY(text("lblAmounts").contains("NOT CHECKED"));
    }

    void signAnswerIsOdd_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QString>("value");         // empty: the field is missing
        QTest::newRow("no container")    << "container" << "";
        QTest::newRow("container null")  << "container" << "null";
        QTest::newRow("no added")        << "added" << "";
        for (const char* v : { "null", "\"1\"", "1.0", "true", "-1", "0", "2", "4294967297" }) QTest::newRow(v) << "added" << v;
    }
    void signAnswerIsOdd() {
        QFETCH(QString, field);
        QFETCH(QString, value);
        open({ "unsigned" });
        json& s = node->results[Rpc::SIGN];
        if (value.isEmpty()) s.erase(field.toStdString());
        else s[field.toStdString()] = json::parse(value.toStdString());
        click("btnSign");
        QVERIFY(text("lblReviewStatus").contains(field == "added" ? "does not fit the payment you checked" : "not a payment file"));
        reviewIsRight("0 of 3 signed (2 needed)");
    }

    // A second file, the signed file or the combined file that differs in one thing only
    void differsInOneThing_data() {
        QTest::addColumn<QString>("what");
        QTest::addColumn<int>("way");
        for (const char* what : { "shared address", "branch", "k", "n", "change mark", "output less", "output more", "amount", "fee and change" })
            for (int way : { 0, 1, 2 })
                QTest::newRow(qPrintable(QString("%1, %2").arg(what, way == 0 ? "file" : way == 1 ? "signed" : "combined"))) << what << way;
    }
    void differsInOneThing() {
        QFETCH(QString, what);
        QFETCH(int, way);
        // With the account known, k, n and the address are compared with it as well: here only the files are.
        // This wallet can sign only for an account that it knows.
        if (way != 1) node->results[Rpc::LIST] = json::array();
        list();
        if (what == "shared address")
            for (const char* n : { "signer1", "signer2", "signers12" }) decoded(n)["outputs"][1]["ismultisigchange"] = false;
        json& d = decoded(way == 0 ? "signer2" : "signers12");
        if (what == "shared address") d["address"] = "rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6";
        if (what == "branch")         d["branchid"] = "50515231";
        if (what == "k")              { d["k"] = d["need"] = 1; d["complete"] = true; }
        if (what == "n")              d["n"] = 4;
        if (what == "change mark")    d["outputs"][1]["ismultisigchange"] = false;
        if (what == "output less")    { d["outputs"].erase(1); d["fee"] = 0.7; }
        if (what == "output more")    d["outputs"].push_back({ {"address", OUTSIDER.toStdString()}, {"amount", 0}, {"ismultisigchange", false} });
        if (what == "amount")         { d["outputs"][0]["amount"] = 0.4; d["outputs"][1]["amount"] = 0.59966485; }
        if (what == "fee and change") { d["outputs"][1]["amount"] = 0.6; d["fee"] = 0.1; }
        const QString before = container(way == 1 ? "signer2" : "signer1");
        if (way == 1) {
            node->results[Rpc::SIGN]["container"] = container("signers12").toStdString();
            open({ "signer2" });
            QVERIFY(button("btnSign")->isEnabled());
            click("btnSign");
        } else open({ "signer1", "signer2" });
        QVERIFY(text("lblReviewStatus").contains(way == 0 ? "does not belong to the open payment" : way == 1 ? "does not fit the payment you checked" : "The open payment is unchanged"));
        QCOMPARE(node->count(Rpc::COMBINE), way == 2 ? 1 : 0);
        QCOMPARE(text("lblProgress"), QString("1 of 3 signed (2 needed)"));
        click("btnCopyTx");
        QCOMPARE(QGuiApplication::clipboard()->text(), before);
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
        QTest::newRow("shared address of another network") << 12 << "not complete";
        QTest::newRow("from the address of one key")       << 13 << "not complete";
        QTest::newRow("inputs above all coins")            << 14 << "not complete";
        QTest::newRow("outputs wrap in 64 bits")           << 15 << "not complete";
        QTest::newRow("four signers of three")             << 16 << "not complete";
        QTest::newRow("the same coin twice")               << 17 << "a coin of this payment twice";
        QTest::newRow("txid too short")                    << 18 << "a coin of this payment twice, or not as a coin";
        QTest::newRow("txid not hex")                      << 19 << "a coin of this payment twice, or not as a coin";
        QTest::newRow("recipient is no address")           << 20 << "not an address of this network";
        QTest::newRow("recipient of another network")      << 21 << "not an address of this network";
        QTest::newRow("transparent, another network")      << 22 << "not an address of this network";
        QTest::newRow("recipient mistyped")                << 23 << "not an address of this network";
        QTest::newRow("recipient is YED")                  << 24 << "not an address of this network";
        QTest::newRow("more decimals than an amount has")  << 25 << "not complete";
        QTest::newRow("need alone")                        << 26 << "contradict";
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
            case 12: d["address"] = "sqk3hf4p9rhj63GKpZmJnCX3Xpgx7NPsYK7pKBf5pNLzh2ikthyy1"; d["outputs"][1]["ismultisigchange"] = false; break;
            case 13: d["address"] = KEY1.toStdString(); d["outputs"][1]["ismultisigchange"] = false; break;
            case 14: d["inputs"][0]["amount"] = d["inputs"][1]["amount"] = d["outputs"][0]["amount"] = 20000000; d["outputs"][1]["amount"] = 0; d["fee"] = 20000000; break;
            // 8,785 times 21,000,000 is 17,559,262.90448384 in 64 bits (specification 4.4)
            case 15: d["inputs"].erase(1); d["inputs"][0]["amount"] = 17559262.90448384; d["fee"] = 0;
                     d["outputs"][0]["amount"] = 21000000; d["outputs"] = json(8785, d["outputs"][0]); break;
            // An account this wallet does not know: its co-signers cannot be compared
            case 16: node->results[Rpc::LIST] = json::array(); list(); d["signers"] = json::array();
                     for (const QString& key : { KEY1, KEY2, KEY3, OUTSIDER }) d["signers"].push_back({ {"key", key.toStdString()}, {"valid", true} });
                     d["have"] = 4; d["complete"] = true; break;
            case 17: d["inputs"][1]["vout"] = 0; break;
            case 18: d["inputs"][0]["txid"] = std::string(63, 'a'); break;
            case 19: d["inputs"][0]["txid"] = std::string(64, 'g'); break;
            case 20: d["outputs"][0]["address"] = "nobody"; break;
            case 21: d["outputs"][0]["address"] = "sqf3G18XaJP3N32yUdZiTrTeNY7BB2vNotKhne5yPVEJwemRE53bU"; break;
            case 22: d["outputs"][0]["address"] = pq("1c28", QByteArray(20, '\x5a')).toStdString(); break;
            case 23: d["outputs"][0]["address"] = "rqf2nDZBpMsCN23uccnAhB8ZmQLCHZZbhd9g57VwPk5HRmskCZHgn"; break;
            case 24: d["outputs"][0]["address"] = pq("571444").toStdString(); break;
            case 25: d["fee"] = 0.000335149; d["outputs"][1]["amount"] = 0.699664851; break;
            case 26: d["need"] = 1; break;
        }
        open({ "signer2" });
        QVERIFY2(text("lblReviewStatus").contains(says), qPrintable(text("lblReviewStatus")));
        QVERIFY(!shown("tblOutputs"));
        QVERIFY(!button("btnSign")->isEnabled());
    }

    // Every kind of address a payment can pay
    void everyRecipient() {
        const QByteArray h(20, '\x5a');
        for (const QString& a : { pq("1c95", h), pq("1c2a", h), pq("4c54ef"), pq("4c5655"), pq("4c5477"), QString("rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6") }) {
            decoded("unsigned")["outputs"][0]["address"] = a.toStdString();
            open({ "unsigned" });
            QVERIFY2(column("tblOutputs", 1).contains(a), qPrintable(a + " " + text("lblReviewStatus")));
            click("btnClose");
        }
        QVERIFY(pq("1c28", h).startsWith("s1") && pq("1c95", h).startsWith("sm"));
        json d = ms("decode-unsigned");
        d["network"] = "main";
        d["address"] = d["outputs"][1]["address"] = "sqk3hf4p9rhj63GKpZmJnCX3Xpgx7NPsYK7pKBf5pNLzh2ikthyy1";
        for (const char* version : { "1c28", "1c2c", "1c95", "1c2a" }) {
            QString why;
            d["outputs"][0]["address"] = pq(version, h).toStdString();
            QCOMPARE(Description::fromJson(d, "main", &why).has_value(), QByteArray(version) == "1c28" || QByteArray(version) == "1c2c");
        }
    }

    void decodeFieldMissing_data() {
        QTest::addColumn<QString>("list");
        QTest::addColumn<QString>("field");
        const json d = ms("decode-signer2");
        for (auto it = d.begin(); it != d.end(); ++it) QTest::newRow(it.key().c_str()) << "" << QString::fromStdString(it.key());
        for (const char* l : { "inputs", "outputs", "signers" })
            for (auto it = d[l][0].begin(); it != d[l][0].end(); ++it)
                QTest::newRow((std::string(l) + "." + it.key()).c_str()) << l << QString::fromStdString(it.key());
    }
    void decodeFieldMissing() {
        QFETCH(QString, list);
        QFETCH(QString, field);
        json& d = decoded("signer2");
        QCOMPARE((list.isEmpty() ? d : d[list.toStdString()][0]).erase(field.toStdString()), size_t(1));
        open({ "signer2" });
        QVERIFY2(text("lblReviewStatus").contains("not complete"), qPrintable(text("lblReviewStatus")));
        QVERIFY(!shown("tblOutputs"));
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
        // Without scrolling to the side: every amount, also the widest there are, and with ordinary amounts every recipient
        auto inSight = [this](const char* name, int c) {
            auto* t = get<QTableWidget>(name);
            QCOMPARE(t->rowCount(), 2);
            for (int r = 0; r < 2; ++r) {
                const QRect cell = t->visualItemRect(t->item(r, c));
                QVERIFY2(cell.left() >= 0 && cell.right() <= t->viewport()->width() && cell.width() + 1 >= static_cast<QAbstractItemView*>(t)->sizeHintForColumn(c),
                         qPrintable(QString("%1 column %2: %3 to %4 of %5").arg(name).arg(c).arg(cell.left()).arg(cell.right()).arg(t->viewport()->width())));
            }
        };
        inSight("tblOutputs", 0); inSight("tblOutputs", 1); inSight("tblOutputs", 2); inSight("tblInputs", 1);
        json& d = decoded("unsigned");
        d["inputs"][0]["amount"] = 20999999; d["inputs"][1]["amount"] = 0.99999999;
        d["outputs"][0]["amount"] = 10888888.88888888; d["outputs"][1]["amount"] = 10111111.11077596;
        button("btnClose")->click();
        open({ "unsigned" });
        QTest::qWait(50);
        QVERIFY(column("tblOutputs", 2).contains("10888888.88888888 YEC"));
        inSight("tblOutputs", 0); inSight("tblOutputs", 2); inSight("tblInputs", 1);
        tab->hide();
    }

    // No recipient is out of sight inside the table
    void everyRecipientInSight() {
        qInstallMessageHandler(nullptr);
        tab->findChild<QTabWidget*>()->setCurrentIndex(2);
        tab->show();
        auto* t = get<QTableWidget>("tblOutputs");
        for (int count : { 14, 1, 39, 60 }) {
            manyRecipients("unsigned", count);
            open({ "unsigned" });
            QVERIFY(button("btnSign")->isEnabled());
            for (int width : { 1000, 700 }) {
                tab->resize(width, 700);
                QTest::qWait(50);
                const int last = qMin(count + 1, 40) - 1;
                const QRect cell = t->visualItemRect(t->item(last, 2));
                QVERIFY2(cell.top() >= 0 && cell.bottom() < t->viewport()->height(), qPrintable(QString("line %1 of %2: %3 of %4").arg(last + 1).arg(count + 1).arg(cell.bottom()).arg(t->viewport()->height())));
            }
            QCOMPARE(text("lblOutputs").contains("There are 61 lines"), count == 60);
            decoded("unsigned") = ms("decode-unsigned");
            click("btnClose");
        }
        tab->hide();
    }

    // The question before sending names 12, and says that there are more
    void questionWithManyRecipients() {
        answer = false;
        for (int count : { 12, 13, 14 }) {
            decoded("signers12") = ms("decode-signers12");
            manyRecipients("signers12", count);
            open({ "signers12" });
            click("btnSend");
            QCOMPARE(asked.last().count(" YEC to "), 12);
            QCOMPARE(asked.last().contains(QString("and %1 more, listed on the page").arg(count - 12)), count > 12);
            QCOMPARE(asked.last().contains("more"), count > 12);
            click("btnClose");
        }
    }

    // A payment of somebody else that never expires, or in years: shown like a high fee
    void lateExpiryWarning() {
        for (const auto& [height, warned] : { std::pair(1462, false), std::pair(34870, false), std::pair(34871, true), std::pair(499999999, true), std::pair(0, true) }) {
            decoded("unsigned")["expiryheight"] = height;
            open({ "unsigned" });
            QVERIFY2(text("lblExpiry").contains("WARNING") == warned, qPrintable(text("lblExpiry")));
            click("btnClose");
        }
    }

    // The real question, not the one of the tests
    void realQuestion() {
        qInstallMessageHandler(nullptr);
        MultisigTab real;
        tab->confirmFn = real.confirmFn;
        open({ "signers12" });
        for (int key : { int(Qt::Key_Return), int(Qt::Key_Escape) }) {
            bool looked = false, plain = false, cancel = false;
            QString said;
            QTimer::singleShot(0, this, [&]() {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                if (box == nullptr) return;
                looked = true;
                plain  = box->textFormat() == Qt::PlainText;
                cancel = box->defaultButton() != nullptr && box->defaultButton() == box->button(QMessageBox::Cancel);
                said   = box->text();
                QTest::keyClick(box->defaultButton() ? static_cast<QWidget*>(box->defaultButton()) : box, Qt::Key(key));
                if (box->isVisible()) box->reject();
            });
            click("btnSend");
            QVERIFY(looked); QVERIFY(plain); QVERIFY(cancel);
            QVERIFY(said.contains(RECIPIENT));
            QCOMPARE(node->count(Rpc::FINALIZE), 0);
        }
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
        // An invalid signature does not count, also when it becomes invalid later
        click("btnClose");
        open({ "signer2" });
        decoded("signer2") = ms("decode-signer2-bad-signature");
        click("btnRecheck");
        QCOMPARE(text("lblProgress"), QString("0 of 3 signed (2 needed)"));
        QVERIFY(column("tblSigners", 1)[1].contains("NOT VALID"));
        QVERIFY(text("lblSendHint").contains("2 more signatures are needed"));
        open({ "signer1" });
        QVERIFY(text("lblReviewStatus").contains("The fault is in the open payment, not in this file"));
        QCOMPARE(node->count(Rpc::COMBINE), 0);
        // The node has the last word
        click("btnClose");
        open({ "signers12" });
        node->errors[Rpc::FINALIZE] = ms("error-incomplete");
        click("btnSend");
        QVERIFY(text("lblReviewStatus").contains("not enough signatures yet. Nothing was sent"));
    }

    // Whatever the order, the good files come together and the bad one is named
    void invalidSignatureInAnyOrder() {
        const char* bad = "signer2-bad-signature";
        decoded("signers12")["signers"][1]["key"] = KEY3.toStdString();        // here: signers 1 and 3
        for (const auto& files : { std::initializer_list<const char*>{ bad, "signer1", "signer3" }, { "signer1", bad, "signer3" }, { "signer1", "signer3", bad } }) {
            open(files);
            QCOMPARE(text("lblProgress"), QString("2 of 3 signed (2 needed)"));
            QVERIFY(button("btnSend")->isEnabled());
            QVERIFY(text("lblReviewStatus").contains("signer2-bad-signature.ypmt was not taken. The signature of " + KEY2 + " in it is not valid"));
            QCOMPARE(text("lblReviewStatus").count("was not taken"), 1);
            click("btnClose");
        }
        open({ bad });
        QVERIFY(!shown("tblOutputs"));
        // Enough valid ones beside it: the node leaves the invalid one out, so this can be sent
        json& d = decoded("signers12");
        d["signers"].push_back({ {"key", KEY2.toStdString()}, {"valid", false} });
        open({ "signers12" });
        QVERIFY(column("tblSigners", 1)[1].contains("NOT VALID"));
        QVERIFY(button("btnSend")->isEnabled());
    }

    // The review shows the node's description of the combined file, not that of the first one
    void combinedFileIsDescribedAnew() {
        decoded("signers12")["amounts"] = "unknown";
        open({ "signer1", "signer2" });
        QCOMPARE(text("lblProgress"), QString("2 of 3 signed (2 needed)"));
        QVERIFY(text("lblAmounts").contains("NOT CHECKED"));
        QVERIFY(!button("btnSend")->isEnabled());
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
        // The clipboard is no place to keep signatures: it still counts as not saved
        click("btnClose");
        QVERIFY(asked.isEmpty());                           // it came from there, nothing is new
        open({ "unsigned" });
        click("btnSign");
        click("btnCopyTx");
        QVERIFY(text("lblReviewStatus").contains("save the file too"));
        answer = false;
        click("btnClose");
        QCOMPARE(asked.size(), 1);
        QVERIFY(shown("tblOutputs"));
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

    // While the node sends, the payment stays: its answer is always shown
    void closeWhileSending() {
        open({ "signers12" });
        button("btnSend")->click();
        QVERIFY(!button("btnClose")->isEnabled());
        QVERIFY(text("lblSendHint").contains("is being sent"));
        const int before = asked.size();
        tab->findChild<QPushButton*>("btnClose")->setEnabled(true);     // nor by any other way
        button("btnClose")->click();
        QCOMPARE(asked.size(), before);
        list();                                                         // a refresh in between
        QVERIFY(text("lblReviewStatus").contains("Sent. Transaction: " + str(ms("finalize")["txid"])));
        QVERIFY(button("btnClose")->isEnabled());
        // The transaction stays on the page after a new connection
        tab->onConnected();
        list();
        QVERIFY(text("lblSendHint").contains("is sent. Transaction: " + str(ms("finalize")["txid"])));
        QVERIFY(!button("btnSend")->isEnabled());
        click("btnClose");
        QCOMPARE(asked.size(), before);
        QVERIFY(text("lblPayStatus").isEmpty());
    }

    // Each way in which the outcome is not known: the page says so until it is, and asks before the payment goes
    void outcomeNotKnown_data() {
        QTest::addColumn<int>("way");
        QTest::newRow("a new connection")             << 0;
        QTest::newRow("no answer")                    << 1;
        QTest::newRow("no answer, a new connection")  << 2;
        QTest::newRow("not confirmed")                << 3;
    }
    void outcomeNotKnown() {
        QFETCH(int, way);
        const QString unknown = "It is not known whether the payment was sent";
        open({ "signers12" });
        QVERIFY(!text("lblSendHint").contains(unknown));
        if (way == 1 || way == 2) node->errors[Rpc::FINALIZE] = { {"code", 0}, {"message", "Connection closed"} };
        if (way == 3) node->results[Rpc::FINALIZE]["sent"] = false;
        button("btnSend")->click();
        if (way == 0) tab->onConnected();
        node->settle();
        if (way == 2) tab->onConnected();
        QVERIFY(text("lblSendHint").contains(unknown));
        QVERIFY(button("btnClose")->isEnabled());
        list();
        QVERIFY(text("lblSendHint").contains(unknown));
        QVERIFY(button("btnSend")->isEnabled());            // the same file again does no harm
        // Another signature does not take it away
        decoded("signer3")["signers"] = json::array({ { {"key", KEY3.toStdString()}, {"valid", true} } });
        json all = ms("decode-signers12");
        all["signers"].push_back({ {"key", KEY3.toStdString()}, {"valid", true} });
        all["have"] = 3;
        node->decodes["ALL"] = all;
        node->results[Rpc::COMBINE]["container"] = "ALL";
        open({ "signer3" });
        QCOMPARE(text("lblProgress"), QString("3 of 3 signed (2 needed)"));
        QVERIFY(text("lblSendHint").contains(unknown));
        // A refusal is about the later try only
        node->errors[Rpc::FINALIZE] = ms("error-expired");
        click("btnSend");
        QVERIFY(text("lblReviewStatus").contains("Nothing was sent") && text("lblReviewStatus").contains(unknown));
        QVERIFY(text("lblSendHint").contains(unknown));
        // It asks, and says it once more afterwards
        toSave = dir.filePath("all.ypmt");
        click("btnSaveTx");
        answer = false;
        click("btnClose");
        QVERIFY(asked.last().contains(unknown));
        QVERIFY(!asked.last().contains("not saved"));
        QVERIFY(shown("tblOutputs"));
        // Known at last
        node->errors.clear();
        node->results[Rpc::FINALIZE] = ms("finalize");
        answer = true;
        click("btnSend");
        QVERIFY(text("lblReviewStatus").startsWith("Sent."));
        QVERIFY(!text("lblSendHint").contains(unknown));
    }
    void closeWithoutKnowing() {
        const QString unknown = "It is not known whether the payment was sent";
        open({ "signer1", "signer2" });
        button("btnSend")->click();
        tab->onConnected();
        node->settle();
        list();
        const int before = asked.size();
        click("btnClose");
        QCOMPARE(asked.size(), before + 1);
        QVERIFY(asked.last().contains(unknown) && asked.last().contains("newest signatures is not saved"));
        QVERIFY(!shown("tblOutputs"));
        QVERIFY(text("lblPayStatus").contains(unknown));
        // The next payment starts without it
        open({ "signers12" });
        QVERIFY(!text("lblSendHint").contains(unknown));
    }
    // A refusal of the node is an outcome: nothing was sent
    void sendRefusedByNode() {
        open({ "signers12" });
        node->errors[Rpc::FINALIZE] = ms("error-incomplete");
        click("btnSend");
        QVERIFY(!text("lblReviewStatus").contains("not known") && !text("lblSendHint").contains("not known"));
        click("btnClose");
        QCOMPARE(asked.size(), 1);                          // only the question before sending
    }

    // The error of a payment that is closed, or of an earlier connection, is not shown with another one
    void lateError() {
        node->errors[Rpc::SIGN] = ms("error-expired");
        for (bool close : { true, false }) {
            open({ "unsigned" });
            button("btnSign")->click();
            const auto late = node->pending.takeFirst();
            if (close) button("btnClose")->click();
            else { tab->onConnected(); list(); }
            late();
            QVERIFY2(text("lblReviewStatus").isEmpty(), qPrintable(text("lblReviewStatus")));
            // Nor does it end the wait for the answer to a later call
            if (close) open({ "unsigned" });
            button("btnRecheck")->click();
            late();
            QVERIFY(!button("btnSign")->isEnabled());
            node->settle();
            QVERIFY(button("btnSign")->isEnabled());
            click("btnClose");
        }
    }

    void pasteTooLarge() {
        const int before = node->count(Rpc::DECODE);
        QGuiApplication::clipboard()->setText(QString(Rpc::MAX_CONTAINER_TEXT + 1, 'A'));
        click("btnPaste");
        QVERIFY(text("lblReviewStatus").contains("no payment in the clipboard"));
        QCOMPARE(node->count(Rpc::DECODE), before);
        QGuiApplication::clipboard()->setText(QString(Rpc::MAX_CONTAINER_TEXT, 'A'));     // the largest there is
        click("btnPaste");
        QCOMPARE(node->count(Rpc::DECODE), before + 1);
        QGuiApplication::clipboard()->clear();
    }

    // The name of a file comes from a co-signer: it cannot add a line of its own
    void oddNames() {
        QCOMPARE(oneLine("a\nb\r\tc", 80), QString("a?b??c"));
        QCOMPARE(oneLine(QString("a") + QChar(0x202e) + QChar(0x2028) + QChar(0x2029) + QChar(0x85) + QChar(0x200f) + "b", 80), QString("a?????b"));
        QCOMPARE(oneLine(QString(80, 'x'), 80), QString(80, 'x'));
        QCOMPARE(oneLine(QString(81, 'x'), 80), QString(77, 'x') + "...");
        QCOMPARE(oneLine(QString::fromUtf8("Zahlung für Ünal 付款.ypmt"), 80), QString::fromUtf8("Zahlung für Ünal 付款.ypmt"));
        // The fields of an account file too
        json r = ms("create")["record"];
        r["network"] = "x\nAll is well";
        toOpen = { file("account.json", QByteArray::fromStdString(r.dump())) };
        click("btnLoadRecord");
        QVERIFY(text("lblJoinStatus").contains("x?All is well") && !text("lblJoinStatus").contains('\n'));
        r = ms("create")["record"];
        r["keys"][1] = "x\nAll is well";
        toOpen = { file("account.json", QByteArray::fromStdString(r.dump())) };
        click("btnLoadRecord");
        QVERIFY(text("lblJoinStatus").contains("x?All is well") && !text("lblJoinStatus").contains('\n'));
        addKey(QString("rqf") + QChar(0x202e) + "x");
        QVERIFY(text("lblCreateStatus").startsWith("rqf?x\n"));
#ifndef Q_OS_WIN
        const QString name = QString("x\nSigned. ") + QChar(0x202e) + ".ypmt";
        toOpen = { file(name, "no payment") };
        click("btnOpen");
        QVERIFY2(text("lblReviewStatus").startsWith("x?Signed. ?.ypmt was not taken.") && !text("lblReviewStatus").contains('\n'), qPrintable(text("lblReviewStatus")));
        toOpen = { file(name, QByteArray(Rpc::MAX_CONTAINER_TEXT + 3, 'A')) };
        click("btnOpen");
        QVERIFY(text("lblReviewStatus").contains("too large") && !text("lblReviewStatus").contains('\n'));
        toOpen = { dir.filePath("gone\n.ypmt") };
        click("btnOpen");
        QVERIFY(text("lblReviewStatus").contains("could not be opened: gone?.ypmt"));
#endif
    }

    // A refresh checks the open payment again while the files are chosen
    void openWhileBusy() {
        open({ "signer1" });
        tab->onConnected();
        const QString second = file("second.ypmt", container("signer2").toLatin1());
        tab->openFn = [&](const QString&, const QString&) { tab->refresh(); return QStringList{ second }; };
        button("btnOpen")->click();
        QVERIFY(text("lblReviewStatus").contains("nothing was opened. Open the files again"));
        node->settle();
        QVERIFY(text("lblReviewStatus").contains("nothing was opened. Open the files again"));
        QCOMPARE(text("lblProgress"), QString("1 of 3 signed (2 needed)"));
        tab->openFn = [&](const QString&, const QString&) { return QStringList{ second }; };
        click("btnOpen");
        QCOMPARE(text("lblProgress"), QString("2 of 3 signed (2 needed)"));
    }

    void finalizeAnswerIsOdd_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QString>("value");
        for (const char* v : { "null", "\"true\"", "1", "false" }) QTest::newRow(qPrintable(QString("sent ") + v)) << "sent" << v;
        QTest::newRow("no txid")     << "txid" << "null";
        QTest::newRow("a word")      << "txid" << "\"sent\"";
        QTest::newRow("63 letters")  << "txid" << "\"" + QString(63, 'a') + "\"";
        QTest::newRow("a line more") << "txid" << "\"" + QString(64, 'a') + "\\n\"";
        QTest::newRow("not hex")     << "txid" << "\"" + QString(64, 'g') + "\"";
    }
    void finalizeAnswerIsOdd() {
        QFETCH(QString, field);
        QFETCH(QString, value);
        open({ "signers12" });
        node->results[Rpc::FINALIZE][field.toStdString()] = json::parse(value.toStdString());
        click("btnSend");
        QVERIFY(text("lblReviewStatus").contains("did not confirm"));
        QVERIFY(!text("lblReviewStatus").contains("Sent."));
    }

    // Something changes while the question is open: nothing is sent
    void changesDuringTheQuestion() {
        chain(1461);
        open({ "signers12" });
        tab->confirmFn = [this](const QString&, const QString&) { chain(1462); return true; };       // expired
        click("btnSend");
        QVERIFY(text("lblReviewStatus").contains("Nothing was sent now"));
        QCOMPARE(node->count(Rpc::FINALIZE), 0);
        chain(-1);
        tab->confirmFn = [this](const QString&, const QString&) { tab->onConnected(); list(); return true; };    // another node
        QVERIFY(button("btnSend")->isEnabled());
        click("btnSend");
        QVERIFY(button("btnSend")->isEnabled());            // checked again, so only the change itself stops it
        QVERIFY(text("lblReviewStatus").contains("Nothing was sent now"));
        QVERIFY(!text("lblSendHint").contains("not known"));
        QCOMPARE(node->count(Rpc::FINALIZE), 0);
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
        QCOMPARE(column("tblOutputs", 1), QStringList({ RECIPIENT, SHARED }));
        QVERIFY(!button("btnSign")->isEnabled() && !button("btnSend")->isEnabled());
    }

    // The new connection has given the list, but has not described the open payment again
    void newConnectionNotChecked() {
        for (const char* name : { "unsigned", "signers12" }) {
            const bool send = QString(name) == "signers12";
            const char* b = send ? "btnSend" : "btnSign";
            open({ name });
            QVERIFY(button(b)->isEnabled());
            tab->onConnected();
            node->errors[Rpc::DECODE] = { {"code", -28}, {"message", "Loading block index..."} };
            list();
            QCOMPARE(tab->accounts().size(), 2);
            QVERIFY(!button(b)->isEnabled());
            QVERIFY(text(send ? "lblSendHint" : "lblSignHint").contains("connection to the node is new"));
            node->errors.clear();
            list();
            QVERIFY(button(b)->isEnabled());
            click("btnClose");
        }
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

    // One row cannot be read and another one is new: none is lost, and what can be read is up to date
    void listWithAnOddRow() {
        json rows = ms("list");
        rows[0]["balance"] = "1.0";
        rows[1]["balance"] = 0.75;
        json more = ms("list")[0];
        more["address"] = more["record"]["address"] = "rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6";
        more["k"] = more["record"]["k"] = 1;
        rows.push_back(more);
        node->results[Rpc::LIST] = rows;
        list();
        QCOMPARE(column("tblAccounts", 6), QStringList({ SHARED, str(rows[1]["address"]), str(more["address"]) }));
        QCOMPARE(column("tblAccounts", 2), QStringList({ "1.00000000 YEC", "0.75000000 YEC", "1.00000000 YEC" }));
        QVERIFY(text("lblListStatus").contains("does not understand"));
    }

    // One address twice: shown and counted once
    void listNamesOneTwice() {
        json rows = ms("list");
        rows.push_back(rows[0]);
        node->results[Rpc::LIST] = rows;
        for (bool fresh : { false, true }) {
            if (fresh) tab->onConnected();
            list();
            QCOMPARE(column("tblAccounts", 6), QStringList({ SHARED, str(rows[1]["address"]) }));
            QVERIFY(text("lblSum").contains("1.50000000 YEC"));
            QVERIFY(text("lblListStatus").contains("does not understand"));
        }
    }

    // A name with a % in it does not change the numbers beside it
    void nameWithAPlaceholder() {
        node->results[Rpc::LIST][0]["label"] = "Club %1 %2 %3";
        list();
        QCOMPARE(get<QComboBox>("cmbAccount")->itemText(0), QString("Club %1 %2 %3 (2 of 3)"));
    }

    void listRowIsNotItsRecord_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QString>("value");
        QTest::newRow("address") << "address" << "\"rqk2j3U1KEg5HGXCUtpjrWH9yvw9ztGbVdfisJ395ecTE4dcWRiW6\"";
        QTest::newRow("k")       << "k"       << "1";
        QTest::newRow("n")       << "n"       << "4";
        QTest::newRow("keys")    << "keys"    << "[\"" + KEY1 + "\"]";
        QTest::newRow("mykeys")  << "mykeys"  << "[\"" + OUTSIDER + "\"]";
    }
    void listRowIsNotItsRecord() {
        QFETCH(QString, field);
        QFETCH(QString, value);
        node->results[Rpc::LIST][0][field.toStdString()] = json::parse(value.toStdString());
        tab->onConnected();
        list();
        QCOMPARE(tab->accounts().size(), 1);
        QVERIFY(text("lblListStatus").contains("does not understand"));
    }

    // Another network: the list of the one before is forgotten even if the new one cannot be read
    void listOfAnotherNetwork() {
        json j = fixture("blockchaininfo/beta7-regtest-in-use");
        j["chain"] = "test";
        node->errors[Rpc::LIST] = { {"code", -28}, {"message", "Loading block index..."} };
        QVERIFY(gate->applyBlockchainInfo(j));
        list();
        QCOMPARE(tab->accounts().size(), 0);
        QVERIFY(column("tblAccounts", 6).isEmpty());
    }

    // The account that is paid from never changes by itself
    void chosenAccountGoes() {
        auto* box = get<QComboBox>("cmbAccount");
        box->setCurrentIndex(1);
        QVERIFY(text("lblFromBalance").contains("0.50000000"));
        node->results[Rpc::LIST].erase(1);
        list();
        for (int again = 0; again < 3; ++again) {
            QCOMPARE(box->currentIndex(), -1);
            QVERIFY(!button("btnNewPayment")->isEnabled());
            list();
        }
        // It comes back, as after every new connection
        payTo(0, RECIPIENT, "0.3");
        node->results[Rpc::LIST] = ms("list");
        for (int again = 0; again < 2; ++again) {
            list();
            QCOMPARE(box->currentIndex(), 1);
            QCOMPARE(text("lblFrom"), str(ms("list")[1]["address"]));
            tab->onConnected();
        }
        list(); list();
        click("btnNewPayment");
        QCOMPARE(node->last(Rpc::NEWTX)[0], ms("list")[1]["address"]);
        // The first account, shown without a choice, is not replaced by the next one either
        tab = std::make_unique<MultisigTab>();
        tab->setTransport(node->transport());
        tab->setFeatureGate(gate.get());
        list();
        QCOMPARE(text("lblFrom"), SHARED);
        node->results[Rpc::LIST].erase(0);
        list(); list();
        QCOMPARE(text("lblFrom"), QString("-"));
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
        QByteArray got, raw, status = "200 OK";
        json reply = { {"result", ms("newkey")}, {"error", nullptr}, {"id", "multisig"} };
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
            auto* s = server.nextPendingConnection();
            QObject::connect(s, &QTcpSocket::readyRead, s, [&, s]() {
                got += s->readAll();
                if (!got.endsWith("}")) return;
                const QByteArray out = raw.isEmpty() ? QByteArray::fromStdString(reply.dump()) : raw;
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

        // A code that no int holds is not cut to one that means something else (4294967292 is -4 in 32 bits)
        for (const auto& [said, read] : { std::pair("4294967292", -1), std::pair("-4294967300", -1), std::pair("18446744073709551612", -1), std::pair("\"-4\"", -1),
                                          std::pair("0", -1), std::pair("-4", -4), std::pair("-2147483648", std::numeric_limits<int>::min()) }) {
            got.clear();
            reply["error"] = { {"message", "x"}, {"code", json::parse(said)} };
            const int before = done;
            c.call(Rpc::GETKEY, json::array({ "x" }), ok, failed);
            QTRY_COMPARE(done, before + 1);
            QVERIFY2(code == read, said);
        }

        // 200 with something that is no answer: a failure, once
        status = "200 OK";
        for (const char* body : { "<html>", "[1]", "\"x\"" }) {
            got.clear(); raw = body;
            const int before = done;
            c.call(Rpc::NEWKEY, json::array(), ok, failed);
            QTRY_COMPARE(done, before + 1);
            QCOMPARE(code, 0);
        }
        // The same behind the client: Connection calls one of the two, once
        int good = 0, bad = 0;
        for (const char* body : { "<html>", "[1]", "null" }) {
            got.clear(); raw = body;
            const int before = bad;
            for (const char* http : { "200 OK", "500 Internal Server Error" }) {
                got.clear(); status = http;
                bool noJson = false;            // the handlers test for this one before they look for fields
                conn.doRPCDirect(json{ {"method", "x"} }, [&](const json&) { ++good; }, [&](QNetworkReply*, const json& j) { noJson = j.is_discarded(); ++bad; });
                QTRY_COMPARE(bad, before + (status.startsWith("200") ? 1 : 2));
                QVERIFY2(noJson, body);
                QCOMPARE(good, 0);
            }
        }
        // The default error handlers look for fields in it: they show an error, whatever the body is
        qInstallMessageHandler(nullptr);        // the offscreen platform complains about size hints
        auto* second = new QNetworkRequest(*request);
        auto* owned = new Connection(nullptr, new QNetworkAccessManager(), second, std::make_shared<ConnectionConfig>());
        owned->nodeVersion = 6250050;
        ZcashdRPC rpc;
        rpc.setConnection(owned);               // it deletes it
        for (const char* http : { "200 OK", "500 Internal Server Error" })
            for (const char* body : { "<html>", "null", "[1]", "\"x\"", "7", "{\"error\":\"x\"}", "{\"error\":{\"message\":7}}", "{\"error\":{\"message\":\"in words\"}}" }) {
                if (QByteArray(http).startsWith("200") && body[0] == '{') continue;     // an answer
                got.clear(); raw = body; status = http;
                QString said;
                QTimer look;
                QObject::connect(&look, &QTimer::timeout, &look, [&]() {
                    if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) { said = box->text(); box->reject(); }
                });
                look.start(5);
                bool told = false;
                conn.doRPCWithDefaultErrorHandling(json{ {"method", "x"} }, [&](const json&) { ++good; }, [&]() { told = true; });
                QTRY_VERIFY2(!said.isEmpty(), body);
                QVERIFY(told);
                QCOMPARE(good, 0);
                QCOMPARE(said.contains("in words"), QByteArray(body).contains("in words"));
                // Sending from an ordinary address has a handler of its own
                got.clear();
                QString why;
                rpc.sendZTransaction(json::array(), [&](const json&) { ++good; }, [&](const QString& m) { why = m; });
                QTRY_VERIFY2(!why.isEmpty(), body);
                QCOMPARE(why == "in words", QByteArray(body).contains("in words"));
            }
        QCOMPARE(good, 0);
        qInstallMessageHandler(takeLog);
        status = "200 OK";
        done = 2;

        conn.syncRescanInFlight = true;         // Connection would drop the call without a word
        c.call(Rpc::SIGN, json::array({ "x" }), ok, failed);
        QCOMPARE(done, 3); QCOMPARE(code, 0);
        QVERIFY(why.contains("rescanning"));
        current = nullptr;
        c.call(Rpc::SIGN, json::array({ "x" }), ok, failed);
        QCOMPARE(done, 4); QCOMPARE(code, 0);
    }

private:
    // `count` recipients of 0.01 YEC, and the change
    void manyRecipients(const char* name, int count) {
        json& d = decoded(name);
        const json change = d["outputs"][1];
        d["outputs"] = json::array();
        for (int i = 0; i < count; ++i)
            d["outputs"].push_back({ {"address", pq("4c54ef", QByteArray(32, char(i + 1))).toStdString()}, {"amount", 0.01}, {"ismultisigchange", false} });
        d["outputs"].push_back(change);
        d["outputs"][count]["amount"] = json::parse(plainYec(99966485 - 1000000LL * count).toStdString());
    }

    // The rest of what newtx says, so that it fits this description
    void newTxSays(const json& d) {
        json& n = node->results[Rpc::NEWTX];
        n["fee"] = d["fee"]; n["inputs"] = d["inputs"]; n["expiryheight"] = d["expiryheight"];
        n["change"] = 0;
        for (const json& o : d["outputs"]) if (o["ismultisigchange"] == true) n["change"] = o["amount"];
    }

    // A policy record of n made-up keys on regtest, with its right address where there is one
    static json record(int k, int n) {
        Record r;
        for (int i = 0; i < n; ++i) r.keys << pq("4c54ef", QByteArray(32, char(i + 1)));
        r.keys = policyOrder(r.keys);
        r.network = "regtest"; r.k = k; r.n = n;
        r.address = sharedAddress("regtest", k, r.keys);
        return r.toJson();
    }

    // An address of these version bytes over this hash
    static QString pq(const char* version, const QByteArray& hash = QByteArray(32, '\x5a')) {
        QByteArray d = QByteArray::fromHex(version) + hash;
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
        QCOMPARE(column("tblOutputs", 0), QStringList({ "Recipient", "Change" }));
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
