// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#include "featuregate.h"

#include "connection.h"
#include "yellowbackcontroller.h"
#include "yellowbackrpc.h"

using json = nlohmann::json;

static constexpr int SECONDS_PER_BLOCK = 75;

// By Feature. The first three are the names in getblockchaininfo.upgrades, the others the keys of
// getblockchaininfo.pqfeatures; all of them name the saved states.
static const char* const NAMES[FeatureGate::FEATURE_COUNT] =
    { "PQReady", "Vault", "Yugen", "sharedsignatures", "multisig", "bonsai" };

// ── Lenient readers: a field of another type counts as absent ─────────────────────────────

static json member(const json& o, const char* key) {
    if (!o.is_object()) return json(nullptr);
    auto it = o.find(key);
    return it == o.end() ? json(nullptr) : *it;
}

static int intOf(const json& o, const char* key) {
    const json v = member(o, key);
    return v.is_number_integer() ? v.get<int>() : -1;
}

static bool boolOf(const json& o, const char* key) {
    const json v = member(o, key);
    return v.is_boolean() && v.get<bool>();
}

static QString strOf(const json& o, const char* key) {
    const json v = member(o, key);
    return v.is_string() ? QString::fromStdString(v.get<std::string>()) : QString();
}

// ── Questions ─────────────────────────────────────────────────────────────────────────────

int FeatureGate::networkTip() const {
    if (verified < 0) return -1;
    if (!isSyncing()) return tip;
    const int known = verified < 0.9999 ? estimated : qMax(estimated, headers);     // before, the headers come in too
    return known > tip ? known : -1;
}

int FeatureGate::blocksLeft(Feature f) const {
    if (state(f) != State::Scheduled) return 0;
    const int from = networkTip();
    return from < 0 ? -1 : qMax(0, height(f) - from);
}

QString FeatureGate::countdown(Feature f, const QDateTime& now) const {
    if (state(f) != State::Scheduled) return QString();
    const int left = blocksLeft(f);
    if (verified < 0) return tr("height %1 (this node is at height %2)").arg(height(f)).arg(tip);
    if (left < 0)     return tr("height %1 (this node is still syncing, at height %2)").arg(height(f)).arg(tip);
    if (left == 0)    return tr("height %1 (the network has probably passed it; this node is still syncing, at height %2)").arg(height(f)).arg(tip);
    return tr("height %1 (about %2 blocks, around %3)").arg(height(f)).arg(left)
        .arg(now.addSecs(qint64(left) * SECONDS_PER_BLOCK).toString("yyyy-MM-dd hh:mm"));
}

std::optional<FeatureGate::Feature> FeatureGate::featureOf(const QString& address, QString* network) {
    // Post-quantum YEC addresses: the network, "q", then the kind (f and s are the two signature
    // schemes, k a k-of-n address, b Bonsai); 53 characters in all.
    static const QRegularExpression pq("^([str])q([fskb])[1-9A-HJ-NP-Za-km-z]{50}$");
    static const QRegularExpression yugen("^yq([tr]?)f1[qpzry9x8gf2tvdw0s3jn54khce6mua7l]{20,}$");

    const QString a = address.trimmed();
    QString net;
    std::optional<Feature> f;
    if (auto m = pq.match(a); m.hasMatch()) {
        net = m.captured(1) == "s" ? "main" : m.captured(1) == "t" ? "test" : "regtest";
        const QString kind = m.captured(2);
        f = kind == "k" ? MULTISIG : kind == "b" ? BONSAI : PQREADY;
    } else if (auto m = yugen.match(a); m.hasMatch()) {
        net = m.captured(1).isEmpty() ? "main" : m.captured(1) == "t" ? "test" : "regtest";
        f = YUGEN;
    } else {
        for (const char* n : { "main", "test", "regtest" })
            if (YellowbackController::looksLikeYellowbackAddressOn(n, a)) {
                net = n;
                f = VAULT;
            }
    }
    if (f && network) *network = net;
    return f;
}

bool FeatureGate::isForeign(const QString& address) const {
    QString net;
    if (chainName.isEmpty() || !featureOf(address, &net)) return false;
    return net != chainName;
}

QString FeatureGate::pqFeaturesText() const {
    if (state(SHARED) == State::Unknown && state(MULTISIG) == State::Unknown && state(BONSAI) == State::Unknown)
        return QString();

    auto one = [this](Feature f, const QString& name) {
        if (isActive(f))
            return tr("%1 on").arg(name);
        if (state(f) == State::Scheduled)
            return tr("%1 off (starts at %2)").arg(name, countdown(f));
        return tr("%1 off").arg(name);
    };
    return tr("Post-quantum features: %1. %2. %3.")
        .arg(one(SHARED, tr("Shared signatures")), one(MULTISIG, tr("Shared addresses")), one(BONSAI, tr("Bonsai")));
}

QString FeatureGate::refusalFor(const QString& address) const {
    QString net;
    const auto f = featureOf(address, &net);
    if (!f) return QString();

    if (isForeign(address))
        return tr("This address belongs to another network (%1). The connected node is on %2.").arg(net, chainName);

    if (isActive(*f)) return QString();

    QString what, who;
    switch (*f) {
        case PQREADY:  what = tr("This is a post-quantum address.");         who = tr("Post-quantum addresses"); break;
        case VAULT:    what = tr("This is a YED address (Yellowback).");     who = tr("Yellowback");             break;
        case YUGEN:    what = tr("This is a Yugen address.");                who = tr("Yugen");                  break;
        case MULTISIG: what = tr("This is a shared address (k of n).");      who = tr("Shared addresses");       break;
        case BONSAI:   what = tr("This is a Bonsai address (test networks only)."); who = tr("Bonsai");          break;
        case SHARED:   return QString();    // no address of its own
    }
    const bool plural = *f == PQREADY || *f == MULTISIG;

    switch (state(*f)) {
        case State::Active:
            return QString();
        case State::Scheduled:
            if (*f == VAULT) return QString();
            return what + " " + (plural ? tr("%1 start at %2.") : tr("%1 starts at %2.")).arg(who, countdown(*f));
        case State::NotSet:
            if (*f == VAULT) return what + " " + tr("Yellowback is not active on this network.");
            return what + " " + (plural ? tr("%1 are not active on this network, so it cannot be paid yet.")
                                        : tr("%1 is not active on this network, so it cannot be paid yet.")).arg(who);
        case State::Unknown:
            break;
    }
    return what + " " + tr("The wallet has not yet learned from the node whether it can be paid on this network. Please try again in a moment.");
}

// ── Replies ───────────────────────────────────────────────────────────────────────────────

// koganyd folds PQREADY into Vault or Yugen where the network gives it no height of its own, and the
// post-quantum rules hold wherever a later upgrade does.
void FeatureGate::implyPqReady(Entries& e) {
    for (Feature later : { VAULT, YUGEN }) {
        const State s = e[later].state;
        if (s != State::Scheduled && s != State::Active) continue;
        Entry& pq = e[PQREADY];
        if (pq.state < s || (pq.state == s && pq.height > e[later].height))
            pq = e[later];
    }
}

bool FeatureGate::applyBlockchainInfo(const json& reply) {
    const int  blocks   = intOf(reply, "blocks");
    const json progress = member(reply, "verificationprogress");
    if (blocks < 0 || !progress.is_number()) return false;

    Entries next;
    next.fill({ State::NotSet, -1 });

    const QString nextBranch = strOf(member(reply, "consensus"), "nextblock");
    const json upgrades = member(reply, "upgrades");
    if (upgrades.is_object()) {
        for (auto it = upgrades.begin(); it != upgrades.end(); ++it) {
            const QString name   = strOf(it.value(), "name");
            const QString status = strOf(it.value(), "status");
            const int     at     = intOf(it.value(), "activationheight");
            for (Feature f : { PQREADY, VAULT, YUGEN }) {
                if (name.compare(NAMES[f], Qt::CaseInsensitive) != 0) continue;
                // The branch ID of the next block names only the last of several upgrades at one height,
                // so the height decides too
                const bool nextIsUnder = QString::fromStdString(it.key()).compare(nextBranch, Qt::CaseInsensitive) == 0
                                         || (at >= 0 && at <= blocks + 1);
                if (status == "active" || (status == "pending" && nextIsUnder))
                    next[f] = { State::Active, at };
                else if (status == "pending")
                    next[f] = { State::Scheduled, at };
            }
        }
    }
    implyPqReady(next);

    const json features = member(reply, "pqfeatures");
    for (Feature f : { SHARED, MULTISIG, BONSAI }) {
        const json o = member(features, NAMES[f]);
        if (!o.is_object()) continue;
        int at = intOf(o, "useheight");
        if (at < 0) at = intOf(o, "height");
        if (boolOf(o, "nextblock"))
            next[f] = { State::Active, at };
        else if (at >= 0)
            next[f] = { State::Scheduled, at };
    }

    // "saplingNoDeposit" is the later name of "saplingWithdrawOnly", the same object
    json wo = member(reply, "saplingNoDeposit");
    if (!wo.is_object()) wo = member(reply, "saplingWithdrawOnly");
    if (const int at = intOf(wo, "height"); at >= 0)
        noDeposit = NoDeposit{ at, boolOf(wo, "nextblock") };
    else
        noDeposit.reset();

    chainName = strOf(reply, "chain");
    profile   = strOf(reply, "testnetprofile");
    verified  = progress.get<double>();
    estimated = qMax(0, intOf(reply, "estimatedheight"));
    headers   = intOf(reply, "headers");
    ++replies;
    set(next, blocks);
    save();
    return true;
}

void FeatureGate::applyActivation(const json& reply) {
    using namespace YellowbackRpc;
    const QString status = strOf(reply, ActivationInfo::STATUS);
    const int     at     = intOf(reply, ActivationInfo::ACTIVATION_HEIGHT);
    const int     blocks = qMax(tip, intOf(reply, ActivationInfo::HEIGHT));

    Entries next = entries;
    if (status == Upgrade::STATUS_ACTIVE || (status == Upgrade::STATUS_PENDING && at >= 0 && at <= blocks + 1))
        next[VAULT] = { State::Active, at };
    else if (status == Upgrade::STATUS_PENDING && at >= 0)
        next[VAULT] = { State::Scheduled, at };
    else
        return;
    implyPqReady(next);
    set(next, blocks);
}

void FeatureGate::set(const Entries& next, int newTip) {
    const Entries old    = entries;
    const int     oldTip = tip, oldCount = countedTo;
    entries   = next;
    tip       = newTip;
    countedTo = networkTip();

    // Only after every state is in place: a slot may ask about another feature
    bool countdowns = false;
    for (int i = 0; i < FEATURE_COUNT; i++) {
        if (next[i].state == State::Scheduled && (next[i] != old[i] || newTip != oldTip || countedTo != oldCount)) countdowns = true;
        if (next[i].state != old[i].state) emit featureStateChanged(Feature(i), old[i].state, next[i].state);
    }
    if (countdowns) emit countdownChanged();
}

void FeatureGate::reset() {
    noDeposit.reset();
    chainName.clear();
    profile.clear();
    verified  = -1;
    headers   = -1;
    estimated = 0;
    Entries unknown;
    set(unknown, -1);
}

// ── The last known state, per network ─────────────────────────────────────────────────────
// Only the height is saved (-1: not set): the state follows from it and the current tip.

static QString savedKey(const QString& network, int feature) {
    return "upgrades/" + network + "/" + NAMES[feature];
}

void FeatureGate::save() const {
    if (chainName.isEmpty()) return;
    QSettings s;
    for (int i = 0; i < FEATURE_COUNT; i++) {
        const QString key = savedKey(network(), i);
        bool ok = false;
        if (s.value(key).toInt(&ok) != entries[i].height || !ok) s.setValue(key, entries[i].height);
    }
    // Once saved under the chain alone, whatever the profile: that may be another testnet's
    if (!profile.isEmpty()) s.remove("upgrades/" + chainName);
}

void FeatureGate::restoreSaved(const QString& chain, int blocks) {
    QSettings s;
    s.beginGroup("upgrades");
    const QStringList saved = s.childGroups().filter(QRegularExpression("^" + QRegularExpression::escape(chain) + "(-|$)"));
    s.endGroup();
    if (saved.size() != 1) return;

    Entries next = entries;
    bool any = false;
    for (int i = 0; i < FEATURE_COUNT; i++) {
        if (next[i].state != State::Unknown) continue;
        bool ok = false;
        const int at = s.value(savedKey(saved.first(), i)).toInt(&ok);
        if (!ok) continue;
        next[i] = at < 0 ? Entry{ State::NotSet, -1 } : Entry{ at <= blocks + 1 ? State::Active : State::Scheduled, at };
        any = true;
    }
    if (any) set(next, blocks);
}

void FeatureGate::poll(Connection* conn, bool testnet, int blocks, const std::function<void()>& cb) {
    if (conn == nullptr) return;
    auto payload = [](const char* method) {
        return json{ {"jsonrpc", "1.0"}, {"id", "someid"}, {"method", method} };
    };
    const int before = replies;
    auto failed = [=, this]() {
        // getinfo does not name regtest: there the saved state is mainnet's, and the node refuses
        // what it does not know
        restoreSaved(testnet ? "test" : "main", blocks);
        conn->doRPCSafe(payload(YellowbackRpc::GETACTIVATION),
            [=, this](const json& reply) { if (replies == before) applyActivation(reply); },
            // "Method not found" says that Yellowback is not available, not that VAULT is not set
            [](QNetworkReply*, const json&) {});
    };
    conn->doRPCSafe(payload("getblockchaininfo"),
        [=, this](const json& reply) { if (applyBlockchainInfo(reply)) cb(); else failed(); },
        [=](QNetworkReply*, const json&) { failed(); });
}
