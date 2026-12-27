#ifndef CONNECTION_H
#define CONNECTION_H

#include "mainwindow.h"
#include "ui_connection.h"
#include "precompiled.h"

using json = nlohmann::json;

class Controller;

enum ConnectionType {
    DetectedConfExternalZcashD = 1,
    UISettingsZCashD,
    InternalZcashD
};

struct ConnectionConfig {
    QString host;
    QString port;
    QString rpcuser;
    QString rpcpassword;
    bool    usingZcashConf;
    bool    zcashDaemon;
    bool    fastsync;
    QString zcashDir;
    QString proxy;

    ConnectionType connType;
};

class Connection;

// True when a parsed JSON-RPC reply is a failure, whatever the HTTP status: not an object, a
// non-null "error", or no "result" member. ycashd answers an error with HTTP 404/500, koganyd
// with HTTP 200 and an error object. `"result": null` with a null error is a success
// (importprivkey, z_importkey, z_setmigration return null).
inline bool isRpcErrorReply(const json& parsed) {
    if (!parsed.is_object()) return true;
    auto err = parsed.find("error");
    if (err != parsed.end() && !err->is_null()) return true;
    return parsed.find("result") == parsed.end();
}

// An "error" that is not an object (a string, a number) becomes {"code": -1, "message": <its text>}, so the
// handlers that show error.message show the node's words instead of the network layer's "Unknown error".
inline void normalizeRpcError(json& parsed) {
    if (!parsed.is_object()) return;
    auto err = parsed.find("error");
    if (err == parsed.end() || err->is_null() || err->is_object()) return;
    const std::string text = err->is_string() ? err->get<std::string>() : err->dump();
    *err = json{ {"code", -1}, {"message", text} };
}

// The rpcpassword written into a freshly created ycash.conf: 24 characters drawn uniformly from
// [0-9A-Za-z] by QRandomGenerator::global() (audit 06/W-1). Declared here for tests/connection_test.cpp.
QString randomPassword();

// The Yugen helpers the bundled ycashd runs (ycash6 6.23.x, doc/yugen-node.md "Helper build"):
// yugen-leafverify (-yugenverifier), yugen-sendbuild (-yugenbuilder) and yewd-yugen (-yugenprover,
// which turns on the node's Yugen account). Returns one -flag=<dir>/<helper> argument for each
// helper present in `dir` (the wallet's own directory, where the package puts them beside ycashd),
// leaving out a flag the node's ycash.conf already sets (`confKeys`, lower-case option names),
// so a user's own choice stands. Nothing is passed for a missing helper: a package or build
// without them starts ycashd exactly as before. And -yugenb2verify=<dir>/b2verify (System B's
// root verifier, ycash6 6.24.x) when b2verify is present and ycash.conf sets yugenbplan but not
// yugenb2verify: a node with a Yugen height needs both, and the plan is never bundled.
// Declared here for tests/connection_test.cpp.
QStringList yugenHelperArgs(const QString& dir, const QSet<QString>& confKeys);

// The lower-case option names set in a ycash.conf (`name=value` lines; comments skipped).
QSet<QString> confOptionNames(const QString& confPath);

class ConnectionLoader {

public:
    ConnectionLoader(MainWindow* main, Controller* rpc);
    ~ConnectionLoader();

    void loadConnection();

private:
    std::shared_ptr<ConnectionConfig> autoDetectZcashConf();
    std::shared_ptr<ConnectionConfig> loadFromSettings();

    Connection* makeConnection(std::shared_ptr<ConnectionConfig> config);

    void doAutoConnect(bool tryEzcashdStart = true);
    void doManualConnect();

    void createZcashConf();
    QString locateZcashConfFile();
    QString zcashConfWritableLocation();
    QString zcashParamsDir();

    bool verifyParams();
    void downloadParams(std::function<void(void)> cb);
    void doNextDownload(std::function<void(void)> cb);
    bool startEmbeddedZcashd();
    bool confirmNodeDataUpgrade();
    static QString embeddedZcashdProgram();

    void refreshZcashdState(Connection* connection, std::function<void(void)> refused);

    void showError(QString explanation);
    void showInformation(QString info, QString detail = "");

    void doRPCSetConnection(Connection* conn);

    QProcess*               ezcashd  = nullptr;

    QDialog*                d;
    Ui_ConnectionDialog*    connD;

    MainWindow*             main;
    Controller*             rpc;

    QNetworkReply* currentDownload = nullptr;
    QFile*         currentOutput   = nullptr;
    QQueue<QUrl>*  downloadQueue   = nullptr;

    QNetworkAccessManager* client  = nullptr; 
    QElapsedTimer downloadTime;
};

/**
 * Represents a connection to a zcashd. It may even start a new zcashd if needed.
 * This is also a UI class, so it may show a dialog waiting for the connection.
*/
class Connection {
public:
    Connection(MainWindow* m, QNetworkAccessManager* c, QNetworkRequest* r, std::shared_ptr<ConnectionConfig> conf);
    ~Connection();

    QNetworkAccessManager*              restclient;
    QNetworkRequest*                    request;
    std::shared_ptr<ConnectionConfig>   config;
    MainWindow*                         main;

    // getinfo.version, read once at connect (ConnectionLoader::refreshZcashdState). 0 means
    // "not read": the node answered getrescaninfo, so it is a v4.5.0-line ycashd, and every call
    // goes out exactly as before. See nodecompat.h.
    int                                 nodeVersion = 0;

    // Ycash 6.20.0 only: an import RPC is running its rescan synchronously inside the node.
    // While it is set, doRPCSafe drops every other call, the way the v4.5.0 path drops calls
    // while getrescaninfo reports a rescan (each would block behind the node's wallet lock).
    bool                                syncRescanInFlight = false;

    void shutdown();

    // `dropped` is called instead of the others when a rescan drops the call
    void doRPCSafe(const json& payload, const std::function<void(json)>& cb, 
                       const std::function<void(QNetworkReply*, const json&)>& ne,
                       const std::function<void()>& dropped = nullptr);
    // `failed` is called before the error dialog opens
    void doRPCWithDefaultErrorHandling(const json& payload, const std::function<void(json)>& cb,
                                       const std::function<void()>& failed = nullptr);
    void doRPCIgnoreError(const json& payload, const std::function<void(json)>& cb) ;
    void doRPCDirect(const json& payload, const std::function<void(json)>& cb, 
                       const std::function<void(QNetworkReply*, const json&)>& ne);

    void showTxError(const QString& error);

    // Batch method. Note: Because of the template, it has to be in the header file. 
    template<class T>
    void doBatchRPC(const QList<T>& payloads,
                     std::function<json(T)> payloadGenerator,
                     std::function<void(QMap<T, json>*)> cb) {    
        auto responses = new QMap<T, json>(); // zAddr -> list of responses for each call. 
        int totalSize = payloads.size();
        if (totalSize == 0)
            return;

        // Keep track of all pending method calls, so as to prevent 
        // any overlapping calls
        static QMap<QString, bool> inProgress;

        QString method = QString::fromStdString(payloadGenerator(payloads[0])["method"]);
        //if (inProgress.value(method, false)) {
        //    qDebug() << "In progress batch, skipping";
        //    return;
        //}

        for (auto item: payloads) {
            json payload = payloadGenerator(item);
            inProgress[method] = true;
            
            QNetworkReply *reply = restclient->post(*request, QByteArray::fromStdString(payload.dump()));

            QObject::connect(reply, &QNetworkReply::finished, [=, this] {
                reply->deleteLater();
                if (shutdownInProgress) {
                    // Ignoring callback because shutdown in progress
                    return;
                }
                
                auto all = reply->readAll();            
                auto parsed = json::parse(all.toStdString(), nullptr, false);

                if (reply->error() != QNetworkReply::NoError) {            
                    qDebug() << QString::fromStdString(parsed.dump());
                    qDebug() << reply->errorString();

                    (*responses)[item] = json::object();    // Empty object
                } else {
                    if (isRpcErrorReply(parsed)) {
                        (*responses)[item] = json::object();    // Empty object
                    } else {
                        (*responses)[item] = parsed["result"];
                    }
                }
            });
        }

        auto waitTimer = new QTimer(main);
        QObject::connect(waitTimer, &QTimer::timeout, [=, this]() {
            if (shutdownInProgress) {
                waitTimer->stop();
                waitTimer->deleteLater();  
                return;
            }

            // If all responses have arrived, return
            if (responses->size() == totalSize) {
                waitTimer->stop();
                
                cb(responses);
                inProgress[method] = false;

                waitTimer->deleteLater();            
            }
        });
        waitTimer->start(100);    
    }

private:
    bool shutdownInProgress = false;    
};

#endif
