// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php .
//
// Offline QTest for randomPassword(), the rpcpassword YecWallet writes into a freshly created
// ycash.conf (audit 06/W-1): the generator used to index the alphabet with sizeof(literal), which
// counts the terminating NUL, so ~15 % of passwords were truncated and ~1.6 % were empty.
// And yugenHelperArgs(), the -yugen* flags the embedded ycashd gets for the bundled Yugen helpers.
// And the JSON-RPC reply handling, against a loopback mock node: an error object is a failure
// whatever the HTTP status (koganyd answers "Method not found" with HTTP 200, ycashd with 404).

#include <QtTest>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "connection.h"

static const QString ALPHABET = QStringLiteral(
    "0123456789"
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz");

using json = nlohmann::json;

// ── The mock node: one connection per request, a fixed HTTP status and body per method ──
struct MockNode {
    struct Answer { QByteArray status; json body; };
    QTcpServer             server;
    QStringList            methods;
    QMap<QString, Answer>  answers;      // a method that is not here: 404 + Method not found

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

    static json methodNotFound() {
        return { {"result", nullptr}, {"error", { {"code", -32601}, {"message", "Method not found"} }}, {"id", "someid"} };
    }

    void answer(QTcpSocket* sock, const QByteArray& body) {
        const QString m = QString::fromStdString(json::parse(body.toStdString()).value("method", std::string()));
        methods << m;
        const Answer a = answers.value(m, Answer{ "404 Not Found", methodNotFound() });
        const QByteArray out = QByteArray::fromStdString(a.body.dump());
        sock->write("HTTP/1.1 " + a.status + "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                    QByteArray::number(out.size()) + "\r\n\r\n" + out);
        sock->disconnectFromHost();
    }
};

// What one call came back with
struct Outcome {
    int  results = 0, errors = 0, drops = 0;
    json result, error;      // the result, or the parsed reply the error handler got
    int  httpError = -1;     // QNetworkReply::NetworkError of the failed call
    bool done() const { return results + errors + drops > 0; }
};

struct Wire {
    MockNode                    node;
    std::unique_ptr<Connection> conn;
    explicit Wire(int nodeVersion = 0) {
        auto req = new QNetworkRequest(QUrl(QString("http://127.0.0.1:%1/").arg(node.server.serverPort())));
        req->setHeader(QNetworkRequest::ContentTypeHeader, "text/plain");
        conn = std::make_unique<Connection>(nullptr, new QNetworkAccessManager(), req, std::make_shared<ConnectionConfig>());
        conn->nodeVersion = nodeVersion;   // 0: the v4.5.0 path, which asks getrescaninfo before each call
    }
    std::shared_ptr<Outcome> call(const QString& method, const std::function<void(const json&)>& read = {}) {
        auto o = std::make_shared<Outcome>();
        const json payload = { {"jsonrpc", "1.0"}, {"id", "someid"}, {"method", method.toStdString()} };
        conn->doRPCSafe(payload,
            [o, read](json r) { if (read) read(r); o->results++; o->result = r; },
            [o](QNetworkReply* reply, const json& parsed) { o->errors++; o->error = parsed; o->httpError = reply->error(); },
            [o]() { o->drops++; });
        return o;
    }
};

static json ok(const json& result) { return { {"result", result}, {"error", nullptr}, {"id", "someid"} }; }

class ConnectionTest : public QObject {
    Q_OBJECT
private slots:
    void rpcErrorReplyShapes();
    void errorWithHttp200IsAnError();
    void stringErrorShowsTheNodesText();
    void rescanInfoNotFoundWithHttp200();
    void rescanInfoNotFoundWithHttp404();
    void rescanInfoOddShapes();
    void rescanInfoRescanning();
    void nullResultIsASuccess();
    void missingResultIsAnError();
    void unexpectedShapeIsAnError();
    void lengthAndAlphabet();
    void firstCharacterCoversAlphabet();
    void yugenHelpersAbsent();
    void yugenHelpersPresent();
    void yugenHelpersConfWins();
    void yugenB2verifyWithPlan();
};

static void makeExecutable(const QString& path, bool exec = true) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\n");
    f.close();
    auto perms = QFile::ReadOwner | QFile::WriteOwner;
    if (exec) perms |= QFile::ExeOwner;
    QVERIFY(f.setPermissions(perms));
}

#ifdef Q_OS_WIN
static const QString EXE = QStringLiteral(".exe");
#else
static const QString EXE;
#endif

void ConnectionTest::yugenHelpersAbsent() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    makeExecutable(dir.filePath("ycashd" + EXE));
    QVERIFY(yugenHelperArgs(dir.path(), {}).isEmpty());
}

void ConnectionTest::yugenHelpersPresent() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    makeExecutable(dir.filePath("yugen-leafverify" + EXE));
    makeExecutable(dir.filePath("yugen-sendbuild" + EXE));
    makeExecutable(dir.filePath("yewd-yugen" + EXE));
    const QString d = QDir(dir.path()).absolutePath();
    const QStringList args = yugenHelperArgs(dir.path(), {});
    QCOMPARE(args, QStringList()
        << "-yugenverifier=" + d + "/yugen-leafverify" + EXE
        << "-yugenbuilder=" + d + "/yugen-sendbuild" + EXE
        << "-yugenprover=" + d + "/yewd-yugen" + EXE);
#ifndef Q_OS_WIN
    // A file that is not executable is not a helper.
    QTemporaryDir dir2;
    makeExecutable(dir2.filePath("yewd-yugen"), false);
    QVERIFY(yugenHelperArgs(dir2.path(), {}).isEmpty());
#endif
}

void ConnectionTest::yugenHelpersConfWins() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    makeExecutable(dir.filePath("yugen-leafverify" + EXE));
    makeExecutable(dir.filePath("yugen-sendbuild" + EXE));
    makeExecutable(dir.filePath("yewd-yugen" + EXE));
    const QString conf = dir.filePath("ycash.conf");
    QFile f(conf);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("rpcuser=u\n# yugenbuilder=/commented/out\nYugenProver = /my/own/yewd-yugen\n");
    f.close();
    const QSet<QString> keys = confOptionNames(conf);
    QVERIFY(keys.contains("yugenprover"));
    QVERIFY(!keys.contains("yugenbuilder"));
    const QString d = QDir(dir.path()).absolutePath();
    QCOMPARE(yugenHelperArgs(dir.path(), keys), QStringList()
        << "-yugenverifier=" + d + "/yugen-leafverify" + EXE
        << "-yugenbuilder=" + d + "/yugen-sendbuild" + EXE);
    QVERIFY(confOptionNames(dir.filePath("missing.conf")).isEmpty());
}

void ConnectionTest::yugenB2verifyWithPlan() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    makeExecutable(dir.filePath("b2verify" + EXE));
    const QString d = QDir(dir.path()).absolutePath();
    // No plan in ycash.conf: b2verify alone is not passed (it is useless without the plan).
    QVERIFY(yugenHelperArgs(dir.path(), {}).isEmpty());
    // The plan named: the bundled verifier is passed with it.
    QCOMPARE(yugenHelperArgs(dir.path(), {"yugenbplan"}), QStringList()
        << "-yugenb2verify=" + d + "/b2verify" + EXE);
    // The conf names its own verifier: it stands.
    QVERIFY(yugenHelperArgs(dir.path(), {"yugenbplan", "yugenb2verify"}).isEmpty());
    // The plan named but no verifier in the package: nothing is passed.
    QTemporaryDir empty;
    QVERIFY(empty.isValid());
    QVERIFY(yugenHelperArgs(empty.path(), {"yugenbplan"}).isEmpty());
}

void ConnectionTest::lengthAndAlphabet() {
    QCOMPARE(ALPHABET.size(), 62);
    for (int n = 0; n < 10000; ++n) {
        const QString p = randomPassword();
        QCOMPARE(p.size(), 24);
        QVERIFY(!p.contains(QChar(0)));
        for (const QChar c : p)
            QVERIFY2(ALPHABET.contains(c), qPrintable(QStringLiteral("unexpected character in %1").arg(p)));
    }
}

// 10,000 draws over 62 symbols: P(some symbol never appears first) < 62 * (61/62)^10000 < 1e-60.
void ConnectionTest::firstCharacterCoversAlphabet() {
    QSet<QChar> seen;
    for (int n = 0; n < 10000; ++n)
        seen.insert(randomPassword().at(0));
    QCOMPARE(seen.size(), 62);
}

void ConnectionTest::rpcErrorReplyShapes() {
    QVERIFY(!isRpcErrorReply(ok(json::object())));
    QVERIFY(!isRpcErrorReply(ok(nullptr)));                                       // importprivkey's success
    QVERIFY(!isRpcErrorReply(json{ {"result", 5} }));                             // no error member at all
    QVERIFY(isRpcErrorReply(MockNode::methodNotFound()));
    QVERIFY(isRpcErrorReply(json{ {"jsonrpc", "2.0"}, {"id", 1}, {"error", { {"code", -32601}, {"message", "x"} }} }));
    QVERIFY(isRpcErrorReply(json{ {"result", 1}, {"error", "a string error"} }));
    QVERIFY(isRpcErrorReply(json{ {"error", nullptr}, {"id", "someid"} }));       // no result member
    QVERIFY(isRpcErrorReply(json::array()));
    QVERIFY(isRpcErrorReply(json(nullptr)));
    QVERIFY(isRpcErrorReply(json(json::value_t::discarded)));
}

// Any call: HTTP 200 + an error object goes to the error handler, with the node's error
void ConnectionTest::errorWithHttp200IsAnError() {
    Wire w(6250000);
    w.node.answers["yed_getinfo"] = { "200 OK", MockNode::methodNotFound() };
    auto o = w.call("yed_getinfo");
    QTRY_VERIFY(o->done());
    QCOMPARE(o->results, 0);
    QCOMPARE(o->errors, 1);
    QCOMPARE(o->httpError, int(QNetworkReply::NoError));
    QCOMPARE(o->error["error"]["code"].get<int>(), -32601);
    QCOMPARE(o->error["error"]["message"].get<std::string>(), std::string("Method not found"));
}

// An error that is a string, at HTTP 200 or 500: the handler gets the node's text as error.message
void ConnectionTest::stringErrorShowsTheNodesText() {
    for (const char* status : { "200 OK", "500 Internal Server Error" }) {
        Wire w(6250000);
        w.node.answers["getinfo"] = { status, json{ {"result", nullptr}, {"error", "wallet is locked"}, {"id", "someid"} } };
        auto o = w.call("getinfo");
        QTRY_VERIFY(o->done());
        QCOMPARE(o->results, 0);
        QCOMPARE(o->errors, 1);
        QCOMPARE(o->error["error"]["code"].get<int>(), -1);
        QCOMPARE(o->error["error"]["message"].get<std::string>(), std::string("wallet is locked"));
    }
    json n = { {"error", 7} };
    normalizeRpcError(n);
    QCOMPARE(n["error"]["message"].get<std::string>(), std::string("7"));
    json obj = MockNode::methodNotFound();
    normalizeRpcError(obj);
    QCOMPARE(obj, MockNode::methodNotFound());
}

// koganyd: getrescaninfo is "Method not found" with HTTP 200. The startup check fails (it used to
// succeed with a null result and crash reading "rescanning"), and a guarded call goes through.
void ConnectionTest::rescanInfoNotFoundWithHttp200() {
    Wire w;
    w.node.answers["getrescaninfo"] = { "200 OK", MockNode::methodNotFound() };
    w.node.answers["getinfo"]       = { "200 OK", ok({ {"version", 1080000}, {"blocks", 7} }) };

    auto check = w.call("getrescaninfo");
    QTRY_VERIFY(check->done());
    QCOMPARE(check->results, 0);
    QCOMPARE(check->errors, 1);
    QCOMPARE(check->error["error"]["code"].get<int>(), -32601);

    w.node.methods.clear();
    auto o = w.call("getinfo");
    QTRY_VERIFY(o->done());
    QCOMPARE(o->errors, 0);
    QCOMPARE(o->drops, 0);
    QCOMPARE(o->results, 1);
    QCOMPARE(o->result["blocks"].get<int>(), 7);
    QCOMPARE(w.node.methods, QStringList({ "getrescaninfo", "getinfo" }));
}

// ycashd's form of the same answer (HTTP 404) is handled the same way
void ConnectionTest::rescanInfoNotFoundWithHttp404() {
    Wire w;
    w.node.answers["getinfo"] = { "200 OK", ok({ {"blocks", 9} }) };
    auto o = w.call("getinfo");
    QTRY_VERIFY(o->done());
    QCOMPARE(o->results, 1);
    QCOMPARE(o->result["blocks"].get<int>(), 9);
    QCOMPARE(w.node.methods, QStringList({ "getrescaninfo", "getinfo" }));
}

// A getrescaninfo result without a boolean "rescanning" is no rescan: the call goes through
void ConnectionTest::rescanInfoOddShapes() {
    const QList<json> shapes = { json(nullptr), json::object(), json{ {"rescanning", "yes"} }, json::array(), json(3) };
    for (const json& shape : shapes) {
        Wire w;
        w.node.answers["getrescaninfo"] = { "200 OK", ok(shape) };
        w.node.answers["getinfo"]       = { "200 OK", ok({ {"blocks", 1} }) };
        auto o = w.call("getinfo");
        QTRY_VERIFY(o->done());
        QVERIFY2(o->results == 1 && o->errors == 0 && o->drops == 0, shape.dump().c_str());
    }
}

// "rescanning": true still drops the call (it would block behind the node's rescan)
void ConnectionTest::rescanInfoRescanning() {
    Wire w;
    w.node.answers["getrescaninfo"] = { "200 OK", ok({ {"rescanning", true}, {"rescanprogress", "0.5"} }) };
    w.node.answers["getinfo"]       = { "200 OK", ok({ {"blocks", 1} }) };
    auto o = w.call("getinfo");
    QTRY_VERIFY(o->done());
    QCOMPARE(o->drops, 1);
    QCOMPARE(o->results, 0);
    QCOMPARE(w.node.methods, QStringList({ "getrescaninfo" }));
}

// "result": null with a null error is a success (importprivkey, z_importkey, z_setmigration)
void ConnectionTest::nullResultIsASuccess() {
    Wire w(6250000);
    w.node.answers["importprivkey"] = { "200 OK", ok(nullptr) };
    auto o = w.call("importprivkey");
    QTRY_VERIFY(o->done());
    QCOMPARE(o->errors, 0);
    QCOMPARE(o->results, 1);
    QVERIFY(o->result.is_null());
}

// A reply with no "result" member and no error is not a success either
void ConnectionTest::missingResultIsAnError() {
    Wire w(6250000);
    w.node.answers["getinfo"] = { "200 OK", json{ {"id", "someid"} } };
    auto o = w.call("getinfo");
    QTRY_VERIFY(o->done());
    QCOMPARE(o->results, 0);
    QCOMPARE(o->errors, 1);
}

// A result the caller cannot read (a field of the wrong type) is reported as a failed call,
// not an exception out of the Qt slot
void ConnectionTest::unexpectedShapeIsAnError() {
    Wire w(6250000);
    w.node.answers["getinfo"] = { "200 OK", ok({ {"blocks", "not a number"} }) };
    auto o = w.call("getinfo", [](const json& r) { (void)r["blocks"].get<int>(); });
    QTRY_VERIFY(o->done());
    QCOMPARE(o->results, 0);
    QCOMPARE(o->errors, 1);
    QCOMPARE(o->error["error"]["code"].get<int>(), -32603);
    QVERIFY(o->error["error"]["message"].get<std::string>().find("unexpected reply to getinfo") == 0);
}

QTEST_MAIN(ConnectionTest)
#include "connection_test.moc"
