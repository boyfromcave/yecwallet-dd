// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#ifndef FEATUREGATE_H
#define FEATUREGATE_H

#include "precompiled.h"

#include <array>
#include <functional>
#include <optional>

class Connection;

// Which network upgrades and features the connected node's network has: not set, scheduled at a
// height, or active. One object, owned by the Controller; the screens ask it and follow its signals.
//
// The source is getblockchaininfo, which both node lines and koganyd serve:
//   - upgrades / consensus : PQREADY, VAULT and YUGEN. Matched by name, because the branch IDs (the
//                            keys) differ between networks.
//   - pqfeatures           : SHARED, MULTISIG and BONSAI. Absent on a 6.25 node: then not set.
// An upgrade without a height is absent from the reply; the status "disabled" means the same here.
//
// Active means that the next block is under the feature's rules: at one block below the height a
// transaction made now is mined at the height or later.
//
// z_gettotalbalance's "yugen" field says nothing about activation (it follows -yugenprover), so it is
// not read here.
class FeatureGate : public QObject {
    Q_OBJECT

public:
    enum Feature { PQREADY, VAULT, YUGEN, SHARED, MULTISIG, BONSAI };
    Q_ENUM(Feature)
    static constexpr int FEATURE_COUNT = BONSAI + 1;

    enum class State {
        Unknown,        // nothing read since connecting: no action is offered
        NotSet,         // no height on this network
        Scheduled,      // height set, the next block is below it
        Active          // the next block is under the rules
    };
    Q_ENUM(State)

    // Sapling takes no more deposits from `height`; `nextblock` when the next block is under the rule
    struct NoDeposit {
        int  height;
        bool nextblock;
    };

    explicit FeatureGate(QObject* parent = nullptr) : QObject(parent) {}

    // ── What the screens ask ──────────────────────────────────────────────────────────────
    State   state(Feature f) const { return entries[f].state; }
    bool    isActive(Feature f) const { return state(f) == State::Active; }
    // The activation height (pqfeatures: the first-use height); -1 when not set or unknown
    int     height(Feature f) const { return entries[f].height; }
    // Blocks from the network's height to the feature's while scheduled, else 0; -1 when the node is
    // still syncing and gives no estimate of the network's height
    int     blocksLeft(Feature f) const;
    // While scheduled: "height 150 (about 41 blocks, around 2026-12-24 10:30)"; else empty.
    // An estimate at 75 seconds per block, from the network's height and not from the node's own while
    // the node is syncing. Where that is not known, or is past the height, the text says so.
    QString countdown(Feature f, const QDateTime& now = QDateTime::currentDateTime()) const;
    // Why `address` cannot be paid on this network now, or an empty string: also for an address this
    // gate has no opinion about (transparent, Sapling, not an address). A YED address is refused only
    // where the vault upgrade is not set; the YEC send form still has to send it to the Yellowback tab.
    QString refusalFor(const QString& address) const;
    // The prefix of `address` belongs to another network than the node's
    bool    isForeign(const QString& address) const;
    // Empty when the network has no such height
    std::optional<NoDeposit> saplingNoDeposit() const { return noDeposit; }
    // getblockchaininfo.chain: "main", "test" or "regtest"; empty until read
    QString chain() const { return chainName; }
    // The chain, with the testnet's profile where the node names one: "main", "test-slow", "regtest"
    QString network() const { return profile.isEmpty() ? chainName : chainName + "-" + profile; }
    int     tipHeight() const { return tip; }
    // How far the node has verified its chain, 0 to 1 (-1: not read)
    double  progress() const { return verified; }
    // The node has every block that it knows a header of. The progress alone does not say so: 99.99% of a
    // long chain leaves hours of blocks out. A node that gives no headers (both node lines and koganyd do)
    // is never complete: its balances are shown as those of a node that is syncing, and none is recorded.
    bool    isComplete() const { return verified >= 0.9999 && headers >= 0 && tip >= headers; }
    // Still catching up. A block or two behind the newest header is a node at work between two blocks.
    bool    isSyncing() const { return tip >= 0 && verified >= 0 && (verified < 0.9999 || headers < 0 || headers > tip + 2); }
    // The chain is known to be complete at `height`, the one a balance was read at. Not before this
    // refresh's reply is here: the last one may tell of a chain that the node is now building again.
    bool    completeAt(int height) const { return isComplete() && tip >= height && tip <= height + 2; }
    // The node's estimate of the network's height while it is syncing; 0 when it gives none
    int     estimatedHeight() const { return estimated; }

    // The feature an address belongs to, by its shape, and the network of its prefix ("main", "test",
    // "regtest"). Empty for every other string.
    static std::optional<Feature> featureOf(const QString& address, QString* network = nullptr);
    // Which of shared signatures, shared addresses and Bonsai the node has on (nextblock). Empty until
    // getblockchaininfo has been read.
    QString pqFeaturesText() const;

    // ── Feeding it ────────────────────────────────────────────────────────────────────────
    // One getblockchaininfo on `conn`. `cb` is called once the gate has taken the reply, so its answers
    // are the reply's. When the call fails, or the reply is not one, `cb` is not called: the gate keeps
    // what it knew, or takes the last state saved for this network, and asks yed_getactivation for
    // VAULT. `testnet` and `blocks` are getinfo's, needed only for that case.
    void    poll(Connection* conn, bool testnet, int blocks, const std::function<void()>& cb);
    // One getblockchaininfo result; false (and nothing changed) when it is not one: "blocks" and
    // "verificationprogress" have to be there and of their type
    bool    applyBlockchainInfo(const nlohmann::json& reply);
    // One yed_getactivation result: VAULT only
    void    applyActivation(const nlohmann::json& reply);
    // Replaces every Unknown by the state saved for this chain, judged at the height `blocks`. The
    // testnets are saved apart; when more than one of them is saved, which one this is cannot be told
    // from the chain alone, and Unknown stays.
    void    restoreSaved(const QString& chain, int blocks);
    // A new connection: the node may be on another network
    void    reset();

signals:
    void    featureStateChanged(FeatureGate::Feature feature, FeatureGate::State oldState, FeatureGate::State newState);
    // A scheduled height or the number of blocks left changed: the countdown texts are out of date
    void    countdownChanged();

private:
    struct Entry {
        State state  = State::Unknown;
        int   height = -1;
        bool operator==(const Entry&) const = default;
    };
    using Entries = std::array<Entry, FEATURE_COUNT>;

    static void implyPqReady(Entries& e);
    void        set(const Entries& next, int newTip);
    int         networkTip() const;     // -1: not known
    void        save() const;

    Entries                  entries;
    std::optional<NoDeposit> noDeposit;
    QString                  chainName;
    QString                  profile;
    int                      tip     = -1;
    int                      headers = -1;      // the height of the best header; -1: not read, or not given
    double                   verified  = -1;
    int                      countedTo = -1;    // networkTip() at the last set()
    int                      estimated = 0;
    int                      replies = 0;       // successful replies so far
};

#endif // FEATUREGATE_H
