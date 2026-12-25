// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#include "multisig.h"

#include "connection.h"
#include "multisigrpc.h"
#include "settings.h"

#include <QCryptographicHash>
#include <QPointer>
#include <QSet>

namespace Multisig {

namespace Rpc = MultisigRpc;

static QString tr(const char* text) { return QCoreApplication::translate("Multisig", text); }

// ── Readers ───────────────────────────────────────────────────────────────────────────────

const json& field(const json& o, const char* key) {
    static const json none(nullptr);
    if (!o.is_object()) return none;
    auto it = o.find(key);
    return it == o.end() ? none : *it;
}

bool read(const json& o, const char* key, int* out) {
    const json& v = field(o, key);
    if (!v.is_number_integer()) return false;
    const auto i = v.get<qint64>();
    if (i < 0 || i > std::numeric_limits<int>::max()) return false;
    *out = int(i);
    return true;
}

static bool read(const json& o, const char* key, bool* out) {
    const json& v = field(o, key);
    if (!v.is_boolean()) return false;
    *out = v.get<bool>();
    return true;
}

static bool read(const json& o, const char* key, QString* out) {
    const json& v = field(o, key);
    if (!v.is_string()) return false;
    *out = QString::fromStdString(v.get<std::string>());
    return true;
}

QString textField(const json& o, const char* key) {
    QString s;
    read(o, key, &s);
    return s;
}

static bool read(const json& o, const char* key, qint64* zat) {
    const auto v = zatOf(field(o, key));
    if (!v) return false;
    *zat = *v;
    return true;
}

static bool read(const json& o, const char* key, QStringList* out) {
    const json& v = field(o, key);
    if (!v.is_array()) return false;
    out->clear();
    for (const json& s : v) {
        if (!s.is_string()) return false;
        *out << QString::fromStdString(s.get<std::string>());
    }
    return true;
}

// ── Amounts ───────────────────────────────────────────────────────────────────────────────

std::optional<qint64> zatOf(const json& yec) {
    if (!yec.is_number()) return std::nullopt;
    const double v = yec.get<double>();
    if (!(v >= 0 && v <= double(MAX_MONEY / COIN))) return std::nullopt;
    const qint64 zat = std::llround(v * double(COIN));
    // The parser keeps no text of the number. Both sides of this division are exact (21e14 is below 2^53), so
    // its result is the double that the 8-decimal text gives: anything else had more decimals.
    if (double(zat) / double(COIN) != v) return std::nullopt;
    return zat;
}

std::optional<qint64> parseAmount(const QString& text) {
    static const QRegularExpression form("^([0-9]{1,8})(?:\\.([0-9]{1,8}))?$");
    const auto m = form.match(text.trimmed());
    if (!m.hasMatch()) return std::nullopt;
    const qint64 zat = m.captured(1).toLongLong() * COIN + m.captured(2).leftJustified(8, '0').toLongLong();
    if (zat <= 0 || zat > MAX_MONEY) return std::nullopt;
    return zat;
}

QString plainYec(qint64 zat) {
    return QString("%1.%2").arg(zat / COIN).arg(zat % COIN, 8, 10, QChar('0'));
}

QString formatYec(qint64 zat) { return plainYec(zat) + " " + Settings::getTokenName(); }

// ── Addresses ─────────────────────────────────────────────────────────────────────────────

static QByteArray sha256(const QByteArray& d) { return QCryptographicHash::hash(d, QCryptographicHash::Sha256); }

static const char B58[] = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

static QByteArray checksum(const QByteArray& d) { return sha256(sha256(d)).left(4); }

// The bytes without the checksum; empty when it is wrong
static QByteArray base58Decode(const QString& text) {
    if (text.size() > 128) return QByteArray();
    QByteArray big;                             // little-endian
    int zeros = 0;
    for (QChar c : text) {
        const char* at = c.unicode() > 0 && c.unicode() < 128 ? strchr(B58, c.toLatin1()) : nullptr;
        if (at == nullptr) return QByteArray();
        int carry = int(at - B58);
        if (carry == 0 && big.isEmpty()) { ++zeros; continue; }
        for (char& b : big) {
            carry += 58 * uchar(b);
            b = char(carry & 0xff);
            carry >>= 8;
        }
        while (carry > 0) { big.append(char(carry & 0xff)); carry >>= 8; }
    }
    std::reverse(big.begin(), big.end());
    big.prepend(QByteArray(zeros, '\0'));
    if (big.size() < 5 || checksum(big.left(big.size() - 4)) != big.right(4)) return QByteArray();
    return big.left(big.size() - 4);
}

static QString base58Encode(QByteArray data) {
    data += checksum(data);
    QByteArray digits;                          // little-endian
    int zeros = 0;
    while (zeros < data.size() && data[zeros] == '\0') ++zeros;
    for (char c : data) {
        int carry = uchar(c);
        for (char& d : digits) {
            carry += 256 * int(d);
            d = char(carry % 58);
            carry /= 58;
        }
        while (carry > 0) { digits.append(char(carry % 58)); carry /= 58; }
    }
    QString out(zeros, '1');
    for (int i = digits.size() - 1; i >= 0; --i) out += QChar(B58[int(digits[i])]);
    return out;
}

// The 3-byte versions of the post-quantum YEC addresses (specification 3.7, D-9, bonsai.md 4)
static const struct { const char* network; Address::Kind kind; const char* version; } VERSIONS[] = {
    { "main",    Address::Falcon, "4ddd04" }, { "main",    Address::SlhDsa, "4dde6a" },
    { "main",    Address::Bonsai, "4ddc8c" }, { "main",    Address::Shared, "4ddd99" },
    { "test",    Address::Falcon, "4f6519" }, { "test",    Address::SlhDsa, "4f667f" },
    { "test",    Address::Bonsai, "4f64a1" }, { "test",    Address::Shared, "4f65ae" },
    { "regtest", Address::Falcon, "4c54ef" }, { "regtest", Address::SlhDsa, "4c5655" },
    { "regtest", Address::Bonsai, "4c5477" }, { "regtest", Address::Shared, "4c5584" },
};

Address decodeAddress(const QString& text) {
    Address a;
    const QByteArray data = base58Decode(text);
    if (data.isEmpty()) return a;
    a.kind = Address::Other;
    if (data.size() != 35) return a;
    for (const auto& v : VERSIONS)
        if (data.left(3) == QByteArray::fromHex(v.version)) {
            a.kind    = v.kind;
            a.network = v.network;
            a.hash    = data.mid(3);
        }
    return a;
}

// An address that a payment on `network` can pay: post-quantum, shared, or transparent
static bool isRecipient(const QString& text, const QString& network) {
    const Address a = decodeAddress(text);
    if (a.kind != Address::Other) return a.kind != Address::Invalid && a.network == network;
    const QByteArray data = base58Decode(text), version = data.left(2).toHex();
    if (data.size() != 22) return false;
    return network == "main" ? version == "1c28" || version == "1c2c" : version == "1c95" || version == "1c2a";
}

QString refuseCosigner(const QString& text, const QString& network, const QStringList& present) {
    const Address a = decodeAddress(text);
    switch (a.kind) {
        case Address::Invalid:
            return tr("This address has a typing mistake (its checksum is wrong), or is not an address of this kind.");
        case Address::Other:
            return tr("This is not a co-signer address. It has to be the address that \"My key\" gives (sqf..., on the test networks tqf... or rqf...).");
        case Address::Shared:
            return tr("This is a shared address, not the address of one co-signer.");
        case Address::SlhDsa:
            return tr("This address uses SLH-DSA signatures. A shared address takes Falcon keys only: ask for the address that \"My key\" gives.");
        case Address::Bonsai:
            return tr("This is a Bonsai address. A shared address takes Falcon keys only: ask for the address that \"My key\" gives.");
        case Address::Falcon:
            break;
    }
    if (a.network != network)
        return tr("This address belongs to another network (%1). The connected node is on %2.").arg(a.network, network);
    if (present.contains(text))
        return tr("This address is already in the list. Every co-signer needs a key of their own.");
    return QString();
}

QStringList policyOrder(QStringList keys) {
    // QByteArray compares as unsigned bytes
    std::sort(keys.begin(), keys.end(), [](const QString& a, const QString& b) { return decodeAddress(a).hash < decodeAddress(b).hash; });
    return keys;
}

QString sharedAddress(const QString& network, int k, const QStringList& keys) {
    const int n = keys.size();
    if (n < 1 || n > Rpc::MAX_N || k < 1 || k > n) return QString();
    QByteArray policy;
    policy.append(char(k)).append(char(n));
    QByteArray last;
    for (const QString& key : policyOrder(keys)) {
        const Address a = decodeAddress(key);
        if (a.kind != Address::Falcon || a.network != network || a.hash == last) return QString();
        policy += last = a.hash;
    }
    for (const auto& v : VERSIONS)
        if (v.kind == Address::Shared && network == v.network)
            return base58Encode(QByteArray::fromHex(v.version) + sha256(QByteArray("YcashPQMultisig1") + '\x02' + policy));
    return QString();
}

// ── The account file ──────────────────────────────────────────────────────────────────────

json Record::toJson() const {
    json list = json::array();
    for (const QString& key : keys) list.push_back(key.toStdString());
    return { {Rpc::TYPE, Rpc::RECORD_TYPE}, {Rpc::VERSION, 1}, {Rpc::NETWORK, network.toStdString()}, {Rpc::SCHEME, 2},
             {Rpc::K, k}, {Rpc::N, n}, {Rpc::KEYS, list}, {Rpc::ADDRESS, address.toStdString()} };
}

QByteArray Record::toFile() const { return QByteArray::fromStdString(toJson().dump(1)) + "\n"; }

std::optional<Record> Record::fromJson(const json& j, const QString& network, QString* why) {
    Record r;
    QString type;
    int version = 0, scheme = 0;
    if (!read(j, Rpc::TYPE, &type) || type != Rpc::RECORD_TYPE) {
        *why = tr("This is not an account file of a shared address.");
        return std::nullopt;
    }
    if (!read(j, Rpc::VERSION, &version) || version != 1) {
        *why = tr("This account file has a version that this wallet does not know.");
        return std::nullopt;
    }
    if (j.size() != 8 || !read(j, Rpc::NETWORK, &r.network) || !read(j, Rpc::SCHEME, &scheme) || scheme != 2 || !read(j, Rpc::K, &r.k) ||
        !read(j, Rpc::N, &r.n) || !read(j, Rpc::KEYS, &r.keys) || !read(j, Rpc::ADDRESS, &r.address)) {
        *why = tr("This account file is damaged: a field is missing, or one is there that does not belong to it.");
        return std::nullopt;
    }
    if (r.network != network) {
        *why = tr("This account file belongs to another network (%1). The connected node is on %2.").arg(oneLine(r.network, 20), network);
        return std::nullopt;
    }
    if (r.n != r.keys.size() || r.n < Rpc::MIN_N || r.n > Rpc::MAX_N || r.k < 1 || r.k > r.n || r.k > Rpc::MAX_K) {
        *why = tr("This account file is damaged: the number of co-signers does not fit.");
        return std::nullopt;
    }
    QStringList present;
    for (const QString& key : r.keys) {
        const QString refused = refuseCosigner(key, network, present);
        if (!refused.isEmpty()) {
            *why = tr("This account file names a co-signer that cannot be used (%1). %2").arg(oneLine(key, 80), refused);
            return std::nullopt;
        }
        present << key;
    }
    if (r.keys != policyOrder(r.keys) || sharedAddress(network, r.k, r.keys) != r.address) {
        *why = tr("This account file was changed: its address does not belong to its co-signers. Do not use it, and ask for a new copy.");
        return std::nullopt;
    }
    return r;
}

// The parser frees nested values by recursion, so a small file of brackets can use up the stack
static bool nestedDeeperThan(const QByteArray& data, int limit) {
    int depth = 0;
    bool inText = false;
    for (int i = 0; i < data.size(); ++i) {
        const char c = data[i];
        if (inText) {
            if (c == '\\') ++i;
            else if (c == '"') inText = false;
        }
        else if (c == '"') inText = true;
        else if (c == '[' || c == '{') { if (++depth > limit) return true; }
        else if (c == ']' || c == '}') --depth;
    }
    return false;
}

std::optional<Record> Record::fromFile(const QByteArray& data, const QString& network, QString* why) {
    if (nestedDeeperThan(data, 2)) {        // the fields, and the list of keys
        *why = tr("This is not an account file of a shared address.");
        return std::nullopt;
    }
    // The parser keeps the last of two fields of one name: count them while it reads
    QSet<QString> names;
    bool twice = false;
    const json j = json::parse(data.toStdString(), [&](int, json::parse_event_t event, json& parsed) {
        if (event == json::parse_event_t::key) {
            const QString name = QString::fromStdString(parsed.get<std::string>());
            twice = twice || names.contains(name);
            names << name;
        }
        return true;
    }, false);
    if (twice) {
        *why = tr("This account file is damaged: a field is there twice.");
        return std::nullopt;
    }
    return fromJson(j, network, why);
}

// ── pqmultisig_list ───────────────────────────────────────────────────────────────────────

std::optional<Account> Account::fromJson(const json& j, const QString& network) {
    Account a;
    QString why, address;
    int k = 0, n = 0;
    QStringList keys;
    const auto record = Record::fromJson(field(j, Rpc::RECORD), network, &why);
    if (!record || !read(j, Rpc::ADDRESS, &address) || !read(j, Rpc::LABEL, &a.label) || !read(j, Rpc::K, &k) || !read(j, Rpc::N, &n) ||
        !read(j, Rpc::KEYS, &keys) || !read(j, Rpc::MYKEYS, &a.mykeys) || !read(j, Rpc::BALANCE, &a.balance) ||
        !read(j, Rpc::UNCONFIRMED, &a.unconfirmed) || !read(j, Rpc::UTXOCOUNT, &a.coins))
        return std::nullopt;
    if (address != record->address || k != record->k || n != record->n || keys != record->keys) return std::nullopt;
    for (const QString& key : a.mykeys)
        if (!keys.contains(key)) return std::nullopt;
    a.record = *record;
    return a;
}

// ── pqmultisig_decode ─────────────────────────────────────────────────────────────────────

std::optional<Description> Description::fromJson(const json& j, const QString& network, QString* why) {
    Description d;
    auto refuse = [&](const QString& text) { *why = text; return std::nullopt; };
    const QString odd = tr("The node's answer about this payment is not complete. It is not shown, and cannot be signed.");

    if (!read(j, Rpc::VERSION, &d.version) || !read(j, Rpc::NETWORK, &d.network) || !read(j, Rpc::BRANCHID, &d.branchid) ||
        !read(j, Rpc::ADDRESS, &d.address) || !read(j, Rpc::K, &d.k) || !read(j, Rpc::N, &d.n) || !read(j, Rpc::FEE, &d.fee) ||
        !read(j, Rpc::EXPIRYHEIGHT, &d.expiryheight) || !read(j, Rpc::HAVE, &d.have) || !read(j, Rpc::NEED, &d.need) ||
        !read(j, Rpc::COMPLETE, &d.complete) || !read(j, Rpc::AMOUNTS, &d.amounts) ||
        !field(j, Rpc::INPUTS).is_array() || !field(j, Rpc::OUTPUTS).is_array() || !field(j, Rpc::SIGNERS).is_array())
        return refuse(odd);

    static const QRegularExpression hash("^[0-9a-f]{64}\\z");
    QSet<QString> coins;
    qint64 in = 0, out = 0;
    for (const json& i : field(j, Rpc::INPUTS)) {
        Input input;
        if (!read(i, Rpc::TXID, &input.txid) || !read(i, Rpc::VOUT, &input.vout) || !read(i, Rpc::AMOUNT, &input.amount)) return refuse(odd);
        const QString coin = input.txid + ":" + QString::number(input.vout);
        if (!hash.match(input.txid).hasMatch() || coins.contains(coin))
            return refuse(tr("The node's answer names a coin of this payment twice, or not as a coin (%1). It is not shown, and cannot be signed.").arg(coin));
        coins << coin;
        if ((in += input.amount) > MAX_MONEY) return refuse(odd);
        d.inputs << input;
    }
    for (const json& o : field(j, Rpc::OUTPUTS)) {
        Output output;
        if (!read(o, Rpc::ADDRESS, &output.address) || output.address.isEmpty() || !read(o, Rpc::AMOUNT, &output.amount) ||
            !read(o, Rpc::CHANGE, &output.change)) return refuse(odd);
        if ((out += output.amount) > MAX_MONEY) return refuse(odd);
        d.outputs << output;
    }
    QSet<QString> keys;
    for (const json& s : field(j, Rpc::SIGNERS)) {
        Signer signer;
        if (!read(s, Rpc::KEY, &signer.key) || !read(s, Rpc::VALID, &signer.valid)) return refuse(odd);
        if (keys.contains(signer.key))
            return refuse(tr("This file holds two signatures of the same co-signer (%1). It is refused.").arg(signer.key));
        keys << signer.key;
        d.signers << signer;
    }

    if (d.version != 1) return refuse(tr("This payment file has a version that this wallet does not know."));
    if (d.network != network)
        return refuse(tr("This payment belongs to another network (%1). The connected node is on %2.").arg(d.network, network));
    const Address a = decodeAddress(d.address);
    if (a.kind != Address::Shared || a.network != network || d.inputs.isEmpty() || d.outputs.isEmpty() ||
        d.k < 1 || d.k > d.n || d.n > Rpc::MAX_N || d.signers.size() > d.n)
        return refuse(odd);
    if (in - out != d.fee || d.need != d.k || d.have != d.signedBy().size() || d.complete != (d.have >= d.k))
        return refuse(tr("The numbers of this payment contradict each other. It is not shown, and cannot be signed."));
    for (const Output& o : d.outputs)
        if (!isRecipient(o.address, network))
            return refuse(tr("This payment pays %1, which is not an address of this network (%2). It cannot be signed.").arg(o.address, network));
        else if (o.change && o.address != d.address)
            return refuse(tr("This payment calls %1 change, but that is not the shared address. It cannot be signed.").arg(o.address));
    return d;
}

QString Description::difference(const Description& other) const {
    if (address != other.address) return tr("it spends from another shared address (%1)").arg(other.address);
    if (version != other.version || network != other.network || branchid != other.branchid || k != other.k || n != other.n)
        return tr("it was made for other rules of the network");
    auto coins = [](const Description& d) {
        QStringList l;
        for (const Input& i : d.inputs) l << i.txid + ":" + QString::number(i.vout);
        return l;
    };
    if (coins(*this) != coins(other)) return tr("it is another payment, which spends other coins");
    if (inputs != other.inputs) return tr("the amount of a coin it spends is different");
    if (outputs.size() != other.outputs.size())
        return tr("it has %1 outputs instead of %2").arg(other.outputs.size()).arg(outputs.size());
    for (int i = 0; i < outputs.size(); ++i) {
        const Output& a = outputs[i];
        const Output& b = other.outputs[i];
        if (a.address != b.address) return tr("a recipient is different: %1 instead of %2").arg(b.address, a.address);
        if (a.amount != b.amount)
            return tr("an amount is different: %1 instead of %2 to %3").arg(formatYec(b.amount), formatYec(a.amount), a.address);
        if (a.change != b.change) return tr("an output is marked as change in only one of them (%1)").arg(a.address);
    }
    if (fee != other.fee) return tr("the fee is different");
    if (expiryheight != other.expiryheight) return tr("it expires at another height");
    return QString();
}

bool Description::fitsNewTx(const json& newtx, qint64 change) const {
    qint64 saidFee = 0, saidChange = 0;
    int saidExpiry = 0;
    if (!read(newtx, Rpc::FEE, &saidFee) || !read(newtx, Rpc::CHANGE_AMOUNT, &saidChange) || !read(newtx, Rpc::EXPIRYHEIGHT, &saidExpiry) ||
        !field(newtx, Rpc::INPUTS).is_array()) return false;
    // The contract does not say that both name the coins in one order
    QStringList said, coins;
    for (const json& i : field(newtx, Rpc::INPUTS)) {
        Input input;
        if (!read(i, Rpc::TXID, &input.txid) || !read(i, Rpc::VOUT, &input.vout) || !read(i, Rpc::AMOUNT, &input.amount)) return false;
        said << QString("%1:%2 %3").arg(input.txid).arg(input.vout).arg(input.amount);
    }
    for (const Input& i : inputs) coins << QString("%1:%2 %3").arg(i.txid).arg(i.vout).arg(i.amount);
    said.sort();
    coins.sort();
    return saidFee == fee && saidChange == change && saidExpiry == expiryheight && said == coins;
}

QString Description::refuseFor(const Account& account) const {
    if (address != account.record.address || k != account.record.k || n != account.record.n)
        return tr("This payment does not fit the account file of the shared address.");
    for (const Signer& s : signers)
        if (!account.record.keys.contains(s.key))
            return tr("This file holds a signature by a key that is not one of the co-signers of this address (%1). It is refused.").arg(s.key);
    return QString();
}

QStringList Description::signedBy() const {
    QStringList l;
    for (const Signer& s : signers) if (s.valid) l << s.key;
    return l;
}

QStringList Description::invalidSigners() const {
    QStringList l;
    for (const Signer& s : signers) if (!s.valid) l << s.key;
    return l;
}

bool Description::amountsChecked() const { return amounts == Rpc::AMOUNTS_CHECKED; }

bool Description::expiresTooLate(int tip) const {
    return expiryheight == 0 || (tip >= 0 && expiryheight > qint64(tip) + 1 + Rpc::EXPIRY_MAX);
}

QString Description::expiryText(int tip) const {
    if (expiryheight == 0) return tr("never expires");
    if (tip < 0) return tr("at height %1").arg(expiryheight);
    if (expired(tip)) return tr("EXPIRED at height %1 (the chain is at %2)").arg(expiryheight).arg(tip);
    return tr("at height %1 (%2 blocks left, %3)").arg(expiryheight).arg(expiryheight - tip).arg(blocksText(expiryheight - tip));
}

QString oneLine(const QString& text, int max) {
    QString out;
    for (const QChar c : text) {
        const auto kind = c.category();
        const bool odd = kind == QChar::Other_Control || kind == QChar::Other_Format || kind == QChar::Separator_Line || kind == QChar::Separator_Paragraph;
        out += odd ? QChar('?') : c;
    }
    return out.size() <= max ? out : out.left(max - 3) + "...";
}

QString blocksText(int blocks) {
    const double hours = blocks * 75.0 / 3600;
    if (hours < 2)  return tr("about %1 minutes").arg(qMax(1, qRound(hours * 60)));
    if (hours < 72) return tr("about %1 hours").arg(qRound(hours));
    return tr("about %1 days").arg(qRound(hours / 24));
}

// ── Errors in plain words ─────────────────────────────────────────────────────────────────

QString explain(const QString& message, int code) {
    static const struct { const char* id; const char* text; bool detail; } TEXTS[] = {
        { "k-out-of-range",           QT_TRANSLATE_NOOP("Multisig", "The number of signatures needed must be between 1 and the number of co-signers."), false },
        { "n-out-of-range",           QT_TRANSLATE_NOOP("Multisig", "A shared address has 2 to 16 co-signers."), false },
        { "k-not-relayable",          QT_TRANSLATE_NOOP("Multisig", "At most 5 signatures can be asked for: the network does not pass on larger payments."), false },
        { "duplicate-key",            QT_TRANSLATE_NOOP("Multisig", "The same co-signer is in the list twice."), false },
        { "key-scheme",               QT_TRANSLATE_NOOP("Multisig", "One of the addresses is not a Falcon address. Ask that co-signer for the address that \"My key\" gives."), true },
        { "key-invalid",              QT_TRANSLATE_NOOP("Multisig", "One of the addresses is not a co-signer address of this network."), true },
        { "record-mismatch",          QT_TRANSLATE_NOOP("Multisig", "The account file does not fit its address. Do not use it, and ask for a new copy."), false },
        { "unknown-policy",           QT_TRANSLATE_NOOP("Multisig", "This wallet does not know the shared address. Load its account file first."), false },
        { "container-malformed",      QT_TRANSLATE_NOOP("Multisig", "This is not a payment file, or it is damaged or was changed. Ask for the file again."), false },
        { "container-version",        QT_TRANSLATE_NOOP("Multisig", "The payment file has a version that the node does not know."), false },
        { "container-network",        QT_TRANSLATE_NOOP("Multisig", "The payment file belongs to another network."), false },
        { "container-shape",          QT_TRANSLATE_NOOP("Multisig", "The payment file holds a transaction of a form that a shared address cannot make. It is refused."), false },
        { "container-mismatch",       QT_TRANSLATE_NOOP("Multisig", "The files belong to different payments. Only files of one payment can be put together."), false },
        { "branch-changed",           QT_TRANSLATE_NOOP("Multisig", "A network upgrade lies between this payment and the next block. Make a new payment after the upgrade."), false },
        { "expired",                  QT_TRANSLATE_NOOP("Multisig", "This payment has expired. Nothing was sent: make a new payment and collect the signatures again."), false },
        { "amount-mismatch",          QT_TRANSLATE_NOOP("Multisig", "The payment file states a false amount for one of its coins. Do not sign it."), false },
        { "amounts-unknown",          QT_TRANSLATE_NOOP("Multisig", "The node could not check the amounts of this payment against its own copy of the chain, so it does not sign."), false },
        { "no-key",                   QT_TRANSLATE_NOOP("Multisig", "This wallet has no key of this shared address, so it cannot sign."), false },
        { "signature-invalid",        QT_TRANSLATE_NOOP("Multisig", "A signature in one of the files is not valid. That co-signer has to sign again."), true },
        { "incomplete",               QT_TRANSLATE_NOOP("Multisig", "There are not enough signatures yet. Nothing was sent."), false },
        { "not-active",               QT_TRANSLATE_NOOP("Multisig", "Shared addresses are not active on this network yet."), false },
        { "too-many-inputs",          QT_TRANSLATE_NOOP("Multisig", "This amount needs too many coins for one payment. First pay a part to the shared address itself, then pay from the result."), true },
        { "expirydelta-out-of-range", QT_TRANSLATE_NOOP("Multisig", "The time to sign must be 4 to 34,560 blocks."), false },
    };
    const QString id = message.section(':', 0, 0).trimmed(), detail = message.section(':', 1).trimmed();
    for (const auto& t : TEXTS)
        if (id == QString("pqmultisig-") + t.id)
            return t.detail && !detail.isEmpty() ? tr(t.text) + " (" + detail + ")" : tr(t.text);
    if (code == Rpc::METHOD_NOT_FOUND_CODE)
        return tr("The connected node has no shared addresses. It needs version 6.25.0-beta7 or later.");
    if (code == Rpc::UNLOCK_NEEDED_CODE)
        return tr("The wallet is locked. Unlock it first (walletpassphrase in the console tab).");
    if (code == 0) return tr("The node did not answer: %1").arg(message);
    return tr("The node refused: %1").arg(message);
}

// ── The calls ─────────────────────────────────────────────────────────────────────────────

void Client::call(const QString& method, const json& params, Ok ok, Failed failed, int waitMs) {
    if (!transport) { failed(tr("not connected"), 0); return; }

    auto done = std::make_shared<bool>(false);
    QPointer<Client> self(this);
    auto first = [=]() {
        if (self.isNull() || *done) return false;
        *done = true;
        return true;
    };
    if (waitMs > 0)
        QTimer::singleShot(waitMs, this, [=]() {
            if (first()) failed(tr("no answer yet. It may be rescanning the chain"), 0);
        });
    transport(method, params,
        [=](const json& result) { if (first()) ok(result); },
        [=](const QString& message, int code) { if (first()) failed(message, code); });
}

Client::Transport Client::overConnection(std::function<Connection*()> connection) {
    return [=](const QString& method, const json& params, Ok ok, Failed failed) {
        Connection* conn = connection();
        if (conn == nullptr)          { failed(tr("not connected"), 0); return; }
        if (conn->syncRescanInFlight) { failed(tr("it is rescanning the chain"), 0); return; }
        const json payload = { {"jsonrpc", "1.0"}, {"id", "multisig"}, {"method", method.toStdString()}, {"params", params} };
        conn->doRPCSafe(payload, ok, [=](QNetworkReply* reply, const json& parsed) {
            const json& error = field(parsed, "error");
            QString message;
            if (read(error, "message", &message)) {
                const json& code = field(error, "code");
                // 0 is for "no answer". A code that is none, or that no int holds, is not cut to another one.
                const auto c = code.is_number_integer() ? code.get<qint64>() : 0;
                const bool fits = c >= std::numeric_limits<int>::min() && c <= std::numeric_limits<int>::max() && !(code.is_number_unsigned() && c < 0);
                failed(message, c == 0 || !fits ? -1 : int(c));
            } else {
                failed(reply != nullptr ? reply->errorString() : tr("unknown error"), 0);
            }
        });
    };
}

}
