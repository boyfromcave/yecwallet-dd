// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#ifndef PQSPEND_H
#define PQSPEND_H

#include "precompiled.h"
#include "mainwindow.h"

#include <optional>

// Spending from a post-quantum address (sqf/sqs, tqf/tqs, rqf/rqs): which call moves which coins.
//
//   an amount        z_sendmany        change goes back to the address
//   all coins (Max)  z_mergetoaddress  leaves mining rewards out
//   mining rewards   z_shieldcoinbase  to one Sapling address
//
// The fee is always null: the node prices such a spend on its size. The fee paid is read afterwards.
namespace PqSpend {

using json = nlohmann::json;

// The node takes at most this many coins into one z_mergetoaddress or z_shieldcoinbase
inline constexpr int COINS_PER_CALL = 50;

// The coins of one address, in YEC. The node lists a mining reward only once it is mature.
struct Coins {
    double rewards = 0;
    double other   = 0;
    double waiting = 0;         // not confirmed and not from this wallet: Max and Shield leave them
    double rewardsNext = 0;     // what the next z_shieldcoinbase moves: the largest rewards
    int    otherCount  = 0;
    bool   otherChange = false; // some of `other` is unconfirmed change, which the node may be set to leave
};

// Per post-quantum address, from a listunspent reply. `own`: the unconfirmed transactions that this wallet made
QMap<QString, Coins> readCoins(const json& listunspent, const QSet<QString>& own = {});
// What a Merge or ShieldRewards moves when it is called now, with its fee. For a Merge it is the most that can go:
// the node leaves out coins that do not pay for themselves, at a price the wallet does not know, and fills up its
// COINS_PER_CALL with the coins behind them.
double amountOf(const Tx& tx, const Coins& coins);
// That amount is not certain, only the most that can go
bool   isAtMost(const Tx& tx, const Coins& coins);

const char* method(const Tx& tx);
// For Merge and ShieldRewards; Controller::fillTxJsonParams has z_sendmany's
json        params(const Tx& tx);

// What the node's answer says is left for another call, and what this one moves. z_sendmany says neither.
struct Rest {
    int                   coins = 0;
    std::optional<double> moved;
};
Rest    restOf(const json& answer);
// The operation id: z_sendmany answers with it, the other two with an object that has it
QString opidOf(const json& answer);

// What can be done with the coins of an address, and why not the rest
struct Actions {
    bool    send   = true;
    bool    shield = true;
    QString reason;
};
// `step`: of the post-quantum coinbase rule at the next block (0: rewards must be shielded); empty: not known
Actions actions(const Coins& coins, std::optional<int> step, bool saplingClosed, bool haveSapling);

// Why "Max" cannot be sent, or an empty string. `can`: what is open for the address instead
QString refusal(const Tx& tx, const Coins& coins, const Actions& can = {});
QString nothingToMove(const Coins& coins);
// The calls that shield everything: the mining rewards, then the other coins. The amounts are set when each is asked.
QList<Tx> shieldSteps(const QString& from, const QString& sapling);
// The node refused the step because its coins do not pay the fee; the steps after it can still be asked
bool leavesNextStep(const Tx& tx, const QString& error);
// The line of the confirm dialog that says what is moved and what stays; empty for a send of an amount
QString note(const Tx& tx, const Coins& coins);

// The fee paid, of a gettransaction reply (which has it negative); empty when it has none
std::optional<double> feeOf(const json& gettransaction);

} // namespace PqSpend

#endif // PQSPEND_H
