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

QMap<QString, Coins> readCoins(const json& listunspent, const QSet<QString>& own) {
    QMap<QString, Coins> out;
    QMap<QString, QList<double>> rewards;
    QMap<QString, int> others;
    if (!listunspent.is_array()) return out;
    for (const json& it : listunspent) {
        if (!it.is_object()) continue;
        const QString address = ZcashdRPC::textOf(it, "address");
        const auto    amount  = ZcashdRPC::numberOf(it, "amount");
        if (!amount || !Settings::isPQTAddress(address) || !isTrue(it, "spendable", true)) continue;
        Coins& c = out[address];
        if (ZcashdRPC::numberOf(it, "confirmations").value_or(1) < 1 && !own.contains(ZcashdRPC::textOf(it, "txid")))
            c.waiting += *amount;
        else if (isTrue(it, "generated", false)) {
            c.rewards += *amount;
            rewards[address] << *amount;
        } else {
            c.other += *amount;
            if (++others[address] <= COINS_PER_CALL) c.otherNext += *amount;     // in the order of listunspent
        }
    }
    for (auto it = rewards.begin(); it != rewards.end(); ++it) {
        std::sort(it->begin(), it->end(), std::greater<double>());               // the largest first
        for (double amount : it->first(qMin<qsizetype>(it->size(), COINS_PER_CALL))) out[it.key()].rewardsNext += amount;
    }
    return out;
}

double amountOf(const Tx& tx, const Coins& coins) {
    return tx.call == Tx::ShieldRewards ? coins.rewardsNext : coins.otherNext;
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
    const char* moved = answer.find("mergingTransparentValue") != answer.end() ? "mergingTransparentValue" : "shieldingValue";
    const double coins = ZcashdRPC::numberOf(answer, "remainingUTXOs").value_or(0);
    return { (int)qBound(0.0, coins, (double)std::numeric_limits<int>::max()), ZcashdRPC::numberOf(answer, moved) };
}

QString opidOf(const json& answer) {
    if (answer.is_string()) return QString::fromStdString(answer.get<std::string>());
    return answer.is_object() ? ZcashdRPC::textOf(answer, "opid") : QString();
}

Actions actions(const Coins& coins, std::optional<int> step, bool saplingClosed, bool haveSapling) {
    Actions a;
    a.shield = !saplingClosed && haveSapling;
    if (coins.rewards <= 0 && coins.other <= 0) {
        a.shield = false;
        a.reason = coins.waiting > 0 ? QObject::tr("The coins of this address are not confirmed yet")
                                     : QObject::tr("This wallet cannot spend the coins of this address now");
        return a;
    }
    // Once Sapling is closed rewards need no shielding: a step 0 is then an old answer, and the node decides
    if (coins.rewards > 0 && coins.other <= 0 && step == 0 && !saplingClosed) {
        a.send   = false;
        a.reason = QObject::tr("These coins are mining rewards: until the network's rule for them changes, they can only be shielded");
    }
    if (!haveSapling && !saplingClosed)
        a.reason += (a.reason.isEmpty() ? "" : ". ") + QObject::tr("To shield, make a y-address first");
    return a;
}

QString refusal(const Tx& tx, const Coins& coins, const Actions& can) {
    if (tx.call != Tx::Merge) return QString();
    if (tx.toAddrs.size() != 1)
        return QObject::tr("\"Max\" from a post-quantum address pays one recipient only. Remove the others, or type the amounts.");
    if (Settings::isYugenAddress(tx.toAddrs[0].addr))
        return QObject::tr("\"Max\" from a post-quantum address cannot pay a Yugen address. Type the amount instead.");
    if (coins.other <= 0 && coins.rewards > 0) {
        const QString why = QObject::tr("The coins of this address are mining rewards, which \"Max\" leaves out.") + " ";
        if (can.shield && can.send) return why + QObject::tr("Shield them from the Balance tab, or type the amount.");
        if (can.shield)             return why + QObject::tr("Shield them from the Balance tab.");
        if (can.send)               return why + QObject::tr("Type the amount instead.");
        return why + can.reason + ".";
    }
    return coins.other <= 0 ? nothingToMove(coins) : QString();
}

QString nothingToMove(const Coins& coins) {
    return coins.waiting > 0 ? QObject::tr("This address has no coins to send yet: %1 is not confirmed.").arg(Settings::getZECDisplayFormat(coins.waiting))
                             : QObject::tr("This address has no coins to send.");
}

QList<Tx> shieldSteps(const QString& from, const QString& sapling) {
    QList<Tx> steps;
    for (Tx::Call call : { Tx::ShieldRewards, Tx::Merge }) {
        Tx tx;
        tx.fromAddr = from;
        tx.toAddrs << ToFields{ sapling, 0, "", "" };
        tx.call = call;
        steps << tx;
    }
    return steps;
}

bool leavesNextStep(const Tx& tx, const QString& error) {
    return tx.call == Tx::ShieldRewards && error.contains("Insufficient coinbase funds");
}

QString note(const Tx& tx, const Coins& coins) {
    if (tx.call == Tx::SendMany) return QString();
    const bool    rewards = tx.call == Tx::ShieldRewards;
    const double  all  = rewards ? coins.rewards : coins.other, rest = all - amountOf(tx, coins);
    const bool    part = Settings::getDecimalString(rest) != "0";
    QString s;
    if (part)
        s = (rewards ? QObject::tr("The %1 largest mining rewards of this address, less the fee set by the node. One transaction takes no more: you are asked again for the rest (%2).")
                     : QObject::tr("%1 coins of this address, less the fee set by the node. One transaction takes no more: you are asked again for the rest (%2)."))
                .arg(COINS_PER_CALL).arg(Settings::getZECDisplayFormat(rest));
    else
        s = rewards ? QObject::tr("All mining rewards of this address, less the fee set by the node.")
                    : QObject::tr("All coins of this address, less the fee set by the node.");
    if (rewards) return s;
    s += " " + QObject::tr("The node leaves out a coin that is worth less than the fee it adds.");
    if (coins.waiting > 0)
        s += " " + QObject::tr("%1 is not confirmed yet and stays.").arg(Settings::getZECDisplayFormat(coins.waiting));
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
