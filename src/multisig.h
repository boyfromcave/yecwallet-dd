// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#ifndef MULTISIG_H
#define MULTISIG_H

#include "precompiled.h"

#include <functional>
#include <optional>

class Connection;

// Shared addresses (k of n): the checks and texts behind the screens of multisigtab.h, and the calls.
// Nothing here writes to the log.
namespace Multisig {

using json = nlohmann::json;

// ── Fields of a node's answer; absent (null, empty) when missing or of another type ────────
const json& field(const json& o, const char* key);
QString     textField(const json& o, const char* key);
bool        read(const json& o, const char* key, int* out);     // false when it is not a whole number from 0 to 2^31 - 1

// ── Amounts, in zatoshi ───────────────────────────────────────────────────────────────────
constexpr qint64 COIN      = 100000000;
constexpr qint64 MAX_MONEY = 21000000 * COIN;
std::optional<qint64> zatOf(const json& yec);               // a JSON number from 0 to 21,000,000 with at most 8 decimals
std::optional<qint64> parseAmount(const QString& text);     // "1.25": above 0, a point, at most 8 decimals
QString plainYec(qint64 zat);                               // "1.25000000", as sent to the node
QString formatYec(qint64 zat);                              // with the unit

// ── Addresses ─────────────────────────────────────────────────────────────────────────────
struct Address {
    enum Kind { Invalid, Falcon, SlhDsa, Bonsai, Shared, Other };   // Invalid: not Base58Check, or a wrong checksum
    Kind       kind = Invalid;
    QString    network;     // "main", "test", "regtest"; empty for Other
    QByteArray hash;
};
Address decodeAddress(const QString& text);
// Why `text` cannot be a co-signer's address on `network`; empty when it can
QString refuseCosigner(const QString& text, const QString& network, const QStringList& present);
// The address of this set of co-signers, computed here; empty when it cannot be one
QString sharedAddress(const QString& network, int k, const QStringList& keys);
// The keys in policy order: ascending key hashes
QStringList policyOrder(QStringList keys);

// ── The account file ──────────────────────────────────────────────────────────────────────
struct Record {
    QString     network, address;
    int         k = 0, n = 0;
    QStringList keys;
    json        toJson() const;
    QByteArray  toFile() const;
    // Checks the form and rebuilds the address. Empty with `why` set when the file is refused.
    static std::optional<Record> fromJson(const json& j, const QString& network, QString* why);
    static std::optional<Record> fromFile(const QByteArray& data, const QString& network, QString* why);
};

// ── One row of pqmultisig_list ────────────────────────────────────────────────────────────
struct Account {
    Record  record;
    QString label;
    QStringList mykeys;
    qint64  balance = 0, unconfirmed = 0;
    int     coins = 0;
    static std::optional<Account> fromJson(const json& j, const QString& network);
};

// ── What the node says a payment file does (pqmultisig_decode) ────────────────────────────
struct Description {
    struct Input  { QString txid; int vout; qint64 amount;    bool operator==(const Input&) const = default; };
    struct Output { QString address; qint64 amount; bool change; bool operator==(const Output&) const = default; };
    struct Signer { QString key; bool valid;                  bool operator==(const Signer&) const = default; };
    int           version = 0;
    QString       network, branchid, address, amounts;
    int           k = 0, n = 0, have = 0, need = 0, expiryheight = 0;
    qint64        fee = 0;
    bool          complete = false;
    QList<Input>  inputs;
    QList<Output> outputs;
    QList<Signer> signers;

    // Empty with `why` set when a field is missing or the numbers contradict each other
    static std::optional<Description> fromJson(const json& j, const QString& network, QString* why);
    // How `other` differs in what it pays; empty when only the signatures do
    QString     difference(const Description& other) const;
    // The fee, coins, change and expiry that pqmultisig_newtx said beside its file are the ones of this description.
    // `change` is what goes back besides the recipients asked for. The mark cannot tell it: the node also marks a
    // recipient that is the shared address itself.
    bool        fitsNewTx(const json& newtx, qint64 change) const;
    // Why this is not a payment of `account`; empty when it is
    QString     refuseFor(const Account& account) const;
    QStringList signedBy() const;           // the keys with a valid signature
    QStringList invalidSigners() const;
    bool        amountsChecked() const;
    // No block after `tip` can hold it. With `tip` below 0 (not known) false.
    bool        expired(int tip) const { return expiryheight != 0 && tip >= 0 && expiryheight < tip + 1; }
    // It never expires, or later than any wallet makes a payment: its signatures stay usable for that long
    bool        expiresTooLate(int tip) const;
    QString     expiryText(int tip) const;
};

// Text of somebody else (a file name, a field of a file) for use inside a message: on one line, without marks that
// turn the direction of the text, and at most `max` characters long
QString oneLine(const QString& text, int max);
// "about 24 hours", at 75 seconds a block
QString blocksText(int blocks);
// A node's error in plain words
QString explain(const QString& message, int code = 0);

// ── The calls ─────────────────────────────────────────────────────────────────────────────
class Client : public QObject {
    Q_OBJECT
public:
    using Ok        = std::function<void(const json& result)>;
    using Failed    = std::function<void(const QString& message, int code)>;    // code 0: the node gave no answer
    using Transport = std::function<void(const QString& method, const json& params, Ok, Failed)>;

    explicit Client(QObject* parent = nullptr) : QObject(parent) {}
    void setTransport(Transport t) { transport = std::move(t); }
    // Exactly one of the two is called, once, unless this object is gone. Without an answer in `waitMs`
    // (0: no limit) it is a failure, and a later answer is dropped: the wallet's Connection drops calls
    // silently while the node rescans.
    void call(const QString& method, const json& params, Ok ok, Failed failed, int waitMs = 120000);

    static Transport overConnection(std::function<Connection*()> connection);
private:
    Transport transport;
};

}

#endif // MULTISIG_H
