// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#include "pqspend.h"
#include "settings.h"
#include "zcashdrpc.h"

namespace PqSpend {

static bool isTrue(const json& o, const char* key, bool absent) {
    auto it = o.find(key);
    return it != o.end() && it->is_boolean() ? it->get<bool>() : absent;
}

QMap<QString, Coins> readCoins(const json& listunspent) {
    QMap<QString, Coins> out;
    if (!listunspent.is_array()) return out;
    for (const json& it : listunspent) {
        if (!it.is_object()) continue;
        const QString address = ZcashdRPC::textOf(it, "address");
        const auto    amount  = ZcashdRPC::numberOf(it, "amount");
        if (!amount || !Settings::isPQTAddress(address) || !isTrue(it, "spendable", true)) continue;
        Coins& c = out[address];
        (isTrue(it, "generated", false) ? c.rewards : c.other) += *amount;
    }
    return out;
}

const char* method(const Tx& tx) {
    switch (tx.call) {
    case Tx::Merge:         return "z_mergetoaddress";
    case Tx::ShieldRewards: return "z_shieldcoinbase";
    default:                return "z_sendmany";
    }
}

json params(const Tx& tx) {
    const std::string from = tx.fromAddr.toStdString(), to = tx.toAddrs[0].addr.toStdString();
    if (tx.call == Tx::ShieldRewards) return json::array({ from, to, nullptr });
    json p = json::array({ json::array({ from }), to, nullptr });
    const QString& memo = tx.toAddrs[0].encodedMemo;
    if (Settings::isZAddress(tx.toAddrs[0].addr) && !memo.trimmed().isEmpty()) {
        p.push_back(nullptr);       // the node's limits of coins and notes
        p.push_back(nullptr);
        p.push_back(memo.toStdString());
    }
    return p;
}

Rest restOf(const json& answer) {
    if (!answer.is_object()) return {};
    const char* value = answer.find("remainingTransparentValue") != answer.end() ? "remainingTransparentValue" : "remainingValue";
    return { (int)ZcashdRPC::numberOf(answer, "remainingUTXOs").value_or(0), ZcashdRPC::numberOf(answer, value).value_or(0) };
}

QString opidOf(const json& answer) {
    if (answer.is_string()) return QString::fromStdString(answer.get<std::string>());
    return answer.is_object() ? ZcashdRPC::textOf(answer, "opid") : QString();
}

Actions actions(const Coins& coins, std::optional<int> step, bool saplingClosed, bool haveSapling) {
    Actions a;
    a.shield = !saplingClosed && haveSapling;
    if (coins.rewards > 0 && coins.other <= 0 && step == 0) {
        a.send   = false;
        a.reason = QObject::tr("These coins are mining rewards: until the network's rule for them changes, they can only be shielded");
    }
    if (!haveSapling && !saplingClosed)
        a.reason += (a.reason.isEmpty() ? "" : ". ") + QObject::tr("To shield, make a y-address first");
    return a;
}

QString refusal(const Tx& tx, const Coins& coins) {
    if (tx.call != Tx::Merge) return QString();
    if (tx.toAddrs.size() != 1)
        return QObject::tr("\"Max\" from a post-quantum address pays one recipient only. Remove the others, or type the amounts.");
    if (Settings::isYugenAddress(tx.toAddrs[0].addr))
        return QObject::tr("\"Max\" from a post-quantum address cannot pay a Yugen address. Type the amount instead.");
    if (coins.other <= 0 && coins.rewards > 0)
        return QObject::tr("The coins of this address are mining rewards, which \"Max\" leaves out. Shield them from the Balance tab, or type the amount.");
    if (coins.other <= 0)
        return QObject::tr("This address has no coins to send.");
    return QString();
}

QList<Tx> shieldSteps(const QString& from, const QString& sapling, const Coins& coins) {
    QList<Tx> steps;
    auto add = [&](Tx::Call call, double amount) {
        if (amount <= 0) return;
        Tx tx;
        tx.fromAddr = from;
        tx.toAddrs << ToFields{ sapling, amount, "", "" };
        tx.fee  = 0;
        tx.call = call;
        tx.note = note(tx, {});
        steps << tx;
    };
    add(Tx::ShieldRewards, coins.rewards);
    add(Tx::Merge, coins.other);
    return steps;
}

QString note(const Tx& tx, const Coins& coins) {
    if (tx.call == Tx::SendMany) return QString();
    const QString again = " " + QObject::tr("If they do not fit into one transaction, you are asked again for the rest.");
    if (tx.call == Tx::ShieldRewards)
        return QObject::tr("All mining rewards of this address, less the fee set by the node.") + again;
    QString s = QObject::tr("All coins of this address, less the fee set by the node.") + again;
    if (coins.rewards > 0)
        s += " " + QObject::tr("Its mining rewards (%1) are not part of this.").arg(Settings::getZECDisplayFormat(coins.rewards));
    return s;
}

std::optional<double> feeOf(const json& gettransaction) {
    if (!gettransaction.is_object()) return std::nullopt;
    const auto fee = ZcashdRPC::numberOf(gettransaction, "fee");
    return fee ? std::optional<double>(qAbs(*fee)) : std::nullopt;
}

} // namespace PqSpend
