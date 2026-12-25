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

// The coins of one address, in YEC. The node lists a mining reward only once it is mature.
struct Coins {
    double rewards = 0;
    double other   = 0;
};

// Per post-quantum address, from a listunspent reply
QMap<QString, Coins> readCoins(const json& listunspent);

const char* method(const Tx& tx);
// For Merge and ShieldRewards; Controller::fillTxJsonParams has z_sendmany's
json        params(const Tx& tx);

// What the node's answer says is left for another call. z_sendmany leaves nothing.
struct Rest {
    int    coins = 0;
    double value = 0;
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

// Why "Max" cannot be sent, or an empty string
QString refusal(const Tx& tx, const Coins& coins);
// The calls that shield everything: the mining rewards, then the other coins
QList<Tx> shieldSteps(const QString& from, const QString& sapling, const Coins& coins);
// The line of the confirm dialog that says what is moved; empty for a send of an amount
QString note(const Tx& tx, const Coins& coins);

// The fee paid, of a gettransaction reply (which has it negative); empty when it has none
std::optional<double> feeOf(const json& gettransaction);

} // namespace PqSpend

#endif // PQSPEND_H
