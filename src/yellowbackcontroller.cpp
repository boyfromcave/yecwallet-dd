// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#include "yellowbackcontroller.h"

#include <algorithm>
#include "yellowbackrpc.h"
#include "vaultrpc.h"
#include "controller.h"
#include "connection.h"
#include "mainwindow.h"
#include "settings.h"

using json = nlohmann::json;

static json rpcPayload(const char* method, const json& params) {
    json payload = {
        {"jsonrpc", "1.0"},
        {"id", "yellowback"},
        {"method", method}
    };
    if (!params.is_null())
        payload["params"] = params;
    return payload;
}

YellowbackController::YellowbackController(MainWindow* main, Controller* rpc) : QObject(nullptr) {
    this->main = main;
    this->rpc  = rpc;

    positions    = new YellowbackPositionsModel(this);
    claimable    = new YellowbackClaimableModel(this);
    transactions = new YellowbackTxModel(this);
    attestors    = new YellowbackAttestorsModel(this);
    pendingClaims = new YellowbackPendingClaimsModel(this);

    reason = tr("Not connected to ycashd yet.");
    if (rpc != nullptr) setFeatureGate(rpc->getFeatureGate());
}

YellowbackController::~YellowbackController() {
    // the models are children of this QObject
}

Connection* YellowbackController::connection() {
    return rpc ? rpc->getConnection() : nullptr;
}

void YellowbackController::log(const QString& line) {
    if (main != nullptr && main->logger != nullptr) main->logger->write(line);
}

// ── Generic call ──────────────────────────────────────────────────────────────────────────

void YellowbackController::call(const char* method, const json& params, OkFn ok, ErrFn err) {
    callOrFail(method, params, ok, [failed = std::move(err)](const QString& msg, bool) { if (failed) failed(msg); });
}

void YellowbackController::callOrFail(const char* method, const json& params, OkFn ok, FailFn fail) {
    // A node of a network without the vault upgrade has none of these commands
    const QString m(method);
    if (!vaultSet() && (m.startsWith("yed_") || m.startsWith("vault_") || m.startsWith("set_"))) {
        const bool silent = gate->state(FeatureGate::VAULT) == FeatureGate::State::Unknown;
        fail(silent ? tr("Waiting for the node.") : tr("Yellowback is not active on this network."), silent);
        return;
    }
    if (transport) {
        transport(QString(method), params, ok,
            [=, this](const QString& msg) {
                if (isIndexUnhealthy(msg)) {
                    healthy = false;
                    setAvailability(false, tr("the index reports it is unhealthy (%1). Fix: restart ycashd with -reindex-yellowback.").arg(msg));
                }
                fail(msg, false);
            });
        return;
    }
    auto conn = connection();
    if (conn == nullptr) {
        fail(tr("Not connected to ycashd."), true);
        return;
    }

    conn->doRPCSafe(rpcPayload(method, params),
        [=, this](const json& result) {
            if (ok) ok(result);
        },
        [=, this](QNetworkReply* reply, const json& parsed) {
            QString msg;
            bool silent = true;     // unless it answered with an error, and not with that it is starting
            if (!parsed.is_discarded() && parsed.is_object() &&
                parsed.find("error") != parsed.end() && parsed["error"].is_object() &&
                parsed["error"].find("message") != parsed["error"].end() && parsed["error"]["message"].is_string()) {
                msg = QString::fromStdString(parsed["error"]["message"].get<json::string_t>());
                silent = false;
                if (parsed["error"].find("code") != parsed["error"].end() && parsed["error"]["code"].is_number_integer()) {
                    // Keep the identifier: the code is what makes "Method not found" unambiguous
                    int code = parsed["error"]["code"].get<json::number_integer_t>();
                    silent = code == YellowbackRpc::RpcErrors::IN_WARMUP_CODE;
                    if (code == YellowbackRpc::RpcErrors::METHOD_NOT_FOUND_CODE && !msg.contains(YellowbackRpc::RpcErrors::METHOD_NOT_FOUND))
                        msg = QString(YellowbackRpc::RpcErrors::METHOD_NOT_FOUND) % " (" % msg % ")";
                }
            } else if (reply != nullptr) {
                msg = reply->errorString();
            } else {
                msg = tr("Unknown error");
            }
            // Every gated command answers `yellowback-unhealthy: …` while the index is
            // unhealthy; take the tab down at once instead of waiting for the next yed_getinfo.
            if (isIndexUnhealthy(msg)) {
                healthy = false;
                setAvailability(false, tr("the index reports it is unhealthy (%1). Fix: restart ycashd with -reindex-yellowback.").arg(msg));
            }
            fail(msg, silent);
        });
}

bool YellowbackController::isMethodNotFound(const QString& m) {
    return m.contains(YellowbackRpc::RpcErrors::METHOD_NOT_FOUND, Qt::CaseInsensitive);
}

bool YellowbackController::isIndexUnhealthy(const QString& m) {
    return m.startsWith(YellowbackRpc::Errors::INDEX_UNHEALTHY, Qt::CaseInsensitive);
}

// ── Lifecycle ─────────────────────────────────────────────────────────────────────────────

void YellowbackController::setAvailability(bool avail, const QString& why) {
    bool changed = (avail != available) || (why != reason);
    available = avail;
    reason    = why;
    if (changed)
        emit availabilityChanged(available, reason);
}

void YellowbackController::onConnected() {
    versionOk = false;
    enabled   = false;
    lastRefreshHeight = -1;
    lastProbe.invalidate();
    confirmedWallet.clear();
    shownWallet.clear();
    walletRound++;
    walletAnswered = balanceKnown = positionsKnown = false;
    heldCents = heldCollateral = -1;
    heldHeight = -1;
    yedHeld = yedUnlocked = false;

    // Connecting resets the gate; the first refresh tells it the network, and onVaultState goes on from there
    if (vaultSet()) probe();
}

void YellowbackController::setFeatureGate(FeatureGate* g) {
    gate = g;
    if (gate == nullptr) return;
    QObject::connect(gate, &FeatureGate::featureStateChanged, this,
        [=, this](FeatureGate::Feature f, FeatureGate::State from, FeatureGate::State to) {
            if (f == FeatureGate::VAULT) onVaultState(from, to);
        });
    QObject::connect(gate, &FeatureGate::countdownChanged, this, [=, this]() { emit infoUpdated(); });
}

bool YellowbackController::vaultSet() const {
    if (gate == nullptr) return true;
    const auto s = gate->state(FeatureGate::VAULT);
    return s == FeatureGate::State::Scheduled || s == FeatureGate::State::Active;
}

std::optional<bool> YellowbackController::shouldShow() const {
    if (vaultSet() || holdsFunds() || Settings::getInstance()->getShowUpcoming()) return true;
    if (gate->state(FeatureGate::VAULT) == FeatureGate::State::Unknown || !walletAnswered) return std::nullopt;
    return false;
}

void YellowbackController::onVaultState(FeatureGate::State from, FeatureGate::State to) {
    using State = FeatureGate::State;
    if (!vaultSet()) {
        versionOk = false;
        enabled   = false;
        // Nothing will be read here: no "Loading" row
        if (to == State::NotSet) {
            if (positions->positionAt(0) == nullptr) positions->setNewData({}, 0);
            if (transactions->txAt(0) == nullptr)  transactions->setNewData({}, 0);
        }
        // The network's figures were the other node's, or of an earlier time
        balanceKnown = positionsKnown = false;
        infoJson = statsJson = activationJson = priceJson = vaultInfoJson = json::object();
        setAvailability(false, to == State::Unknown ? tr("Not connected to ycashd yet.") : tr("Yellowback is not active on this network."));
    } else if (from != to) {
        // Also from scheduled to active and back: what the node answered before says nothing about now
        probe();
    }
    // The node may have been started again with another wallet
    if (to == State::Unknown) {
        confirmedWallet.clear();
        walletAnswered = false;
        walletRound++;
    } else {
        if (heldNetwork != gate->network()) {
            heldNetwork = gate->network();
            heldCents = heldCollateral = -1;
            heldHeight = -1;
        }
        loadHeld();
        refreshWallet();
    }
    emit infoUpdated();
}

// ── What this wallet holds, for a node without Yellowback ─────────────────────────────────
// A wallet that holds YED or vaults shows them also on a node that cannot answer for them, for example
// one started without the upgrade's height. Saved per network and per wallet, with the height: another
// wallet's or another network's figures are never shown, and nothing is saved before the node has named
// the wallet it has open.

static QString heldKey(const FeatureGate* gate, const QString& wallet, const char* what) {
    return "yellowback/held/" + gate->network() + "/" + wallet + "/" + what;
}

void YellowbackController::refreshWallet() {
    if (gate == nullptr) return;
    confirmedWallet.clear();
    balanceRead = positionsRead = false;
    const int round = ++walletRound;
    call("getwalletinfo", json(nullptr),
        [=, this](const json& w) {
            if (round != walletRound) return;
            for (const char* key : { "mnemonic_seedfp", "seedfp", "legacy_seedfp" })
                if (confirmedWallet.isEmpty()) confirmedWallet = YellowbackJson::toStr(w, key).left(16);
            if (confirmedWallet != shownWallet) {
                // Another wallet: the last one's figures go, and this one's are asked for
                if (!shownWallet.isEmpty()) forgetWalletData();
                shownWallet = confirmedWallet;
                heldCents = heldCollateral = -1;
                heldHeight = -1;
            }
            walletAnswered = true;
            yedHeld     = YellowbackJson::toBool(w, "yed_held", false);
            yedUnlocked = YellowbackJson::toBool(w, "yed_unlocked", false);
            // A wallet restored from its phrase is still looking for its coins in a chain that is complete
            restoring   = YellowbackJson::toBool(w, "restore_in_progress", false);
            locked      = YellowbackJson::toInt(w, "unlocked_until", -1) == 0;      // absent: not encrypted
            loadHeld();
            saveHeld();
            emit walletRead();
            emit infoUpdated();
        },
        [=, this](const QString& e) { log("getwalletinfo: " + e); });
}

void YellowbackController::forgetWalletData() {
    // What this round has already read is the new wallet's
    if (!balanceRead) {
        balanceKnown = false;
        confirmed = unconfirmed = 0;
        spendable = -1;
        emit balanceUpdated();
        if (versionOk) refreshBalance();
    }
    if (!positionsRead) {
        applyPositions(json::array(), false);
        positionsKnown = false;
        applyTransactions(json::array());
        if (versionOk) { refreshPositions(); refreshTransactions(); }
    }
}

void YellowbackController::saveHeld() {
    if (gate == nullptr || confirmedWallet.isEmpty() || gate->network().isEmpty() || !available || !balanceRead || !positionsRead) return;
    if (restoring || !gate->completeAt(indexHeight)) return;     // the coins may come with a later block
    const qint64 cents = confirmed + unconfirmed, collateral = activeCollateral() + otherCollateral();
    if (cents == heldCents && collateral == heldCollateral && indexHeight == heldHeight) return;    // on file (loadHeld)
    heldCents      = cents;
    heldCollateral = collateral;
    heldHeight     = indexHeight;
    QSettings s;
    s.setValue(heldKey(gate, confirmedWallet, "cents"), heldCents);
    s.setValue(heldKey(gate, confirmedWallet, "collateral"), heldCollateral);
    s.setValue(heldKey(gate, confirmedWallet, "height"), heldHeight);
}

// Only now it is known whether this refresh's balances are complete
void YellowbackController::chainRead() {
    saveHeld();
    if (gate->isSyncing() == wasSyncing) return;
    wasSyncing = gate->isSyncing();
    emit infoUpdated();
}

void YellowbackController::loadHeld() {
    if (gate == nullptr || confirmedWallet.isEmpty() || gate->network().isEmpty()) return;
    QSettings s;
    heldCents      = s.value(heldKey(gate, confirmedWallet, "cents"), -1).toLongLong();
    heldCollateral = s.value(heldKey(gate, confirmedWallet, "collateral"), -1).toLongLong();
    heldHeight     = s.value(heldKey(gate, confirmedWallet, "height"), -1).toInt();
}

// A node that builds its chain again answers for a height at which the coins may not have been there yet
bool YellowbackController::behindRecord() const {
    return holdsFunds() && (restoring || (gate != nullptr && !gate->isComplete() && heldHeight > indexHeight));
}

bool YellowbackController::catchingUp() const { return restoring || (gate != nullptr && gate->isSyncing()); }

QString YellowbackController::whyCatchingUp() const {
    return restoring ? tr("the wallet is still being restored") : tr("the node is still syncing");
}

// While the node is syncing or the wallet is being restored, that it knows of no coins does not say that there are none
bool YellowbackController::balanceIsLive() const {
    return available && balanceKnown && !behindRecord() && !(catchingUp() && confirmed + unconfirmed == 0);
}

bool YellowbackController::positionsAreLive() const {
    return available && positionsKnown && !behindRecord() && !(catchingUp() && positions->positionAt(0) == nullptr);
}

void YellowbackController::probe() {
    lastProbe.start();
    call(YellowbackRpc::GETINFO, json(nullptr),
        [=, this](const json& info) {
            applyInfo(info);
            if (versionOk) refresh(true);
        },
        [=, this](const QString& e) {
            if (isMethodNotFound(e)) {
                // rpcversion 5 (U-22): the yed_* commands exist only where the vault upgrade and the
                // network's YED attestor set are both configured; no conf flag enables them
                setAvailability(false, tr("the connected ycashd has no Yellowback RPCs (%1). Yellowback runs where the vault upgrade "
                                          "and the network's YED attestor set are configured; this network has none yet "
                                          "(on regtest: -nuparams=6d5b7a31:<height> -yellowbackattestorset=<setid>).").arg(e));
            } else {
                setAvailability(false, tr("yed_getinfo failed: %1").arg(e));
            }
            emit infoUpdated();
        });
}

// The whole of the availability decision, from one yed_getinfo result. Also the entry point
// of the offline feed, so the version and enabled checks live here and not in onConnected.
void YellowbackController::applyInfo(const json& info) {
    using namespace YellowbackRpc::Info;
    infoJson = info.is_object() ? info : json::object();
    enabled  = YellowbackJson::toBool(info, ENABLED, true);
    int version = (int)YellowbackJson::toInt(info, RPCVERSION, -1);

    if (!enabled) {
        versionOk = false;
        setAvailability(false, tr("Yellowback is not enabled on this ycashd: the vault upgrade or the network's YED attestor set is not configured."));
        emit infoUpdated();
        return;
    }
    if (version < Settings::getYellowbackMinRpcVersion() || version > Settings::getYellowbackRpcVersion()) {
        versionOk = false;
        setAvailability(false, tr("this YecWallet understands Yellowback RPC versions %1 to %2 but the node reports version %3. "
                                  "Update YecWallet (or ycashd) so the two match; the Yellowback tab is disabled until then.")
                                  .arg(Settings::getYellowbackMinRpcVersion()).arg(Settings::getYellowbackRpcVersion()).arg(version));
        emit infoUpdated();
        return;
    }
    versionOk = true;

    net              = YellowbackJson::toStr (info, NETWORK, net);
    indexHeight      = (int)YellowbackJson::toInt(info, HEIGHT, indexHeight);
    tipHeight        = (int)YellowbackJson::toInt(info, CHAIN_HEIGHT, tipHeight);
    indexStartHeight = (int)YellowbackJson::toInt(info, START_HEIGHT, indexStartHeight);
    // v2 has no `synced` field: the index moves inside ConnectBlock (V2), so its tip is the
    // chain tip whenever the node is not in initial block download or a reindex.
    synced           = indexHeight >= 0 && indexHeight == tipHeight;
    healthy          = YellowbackJson::toBool(info, HEALTHY, false);
    if (info.is_object() && info.find(PARAMS) != info.end() && info[PARAMS].is_object())
        paramsJson = info[PARAMS];
    positions->setRules(inTermClaims(), claimThresholdBps());

    if (!healthy) {
        QString why = YellowbackJson::toStr(info, UNHEALTHY_REASON, tr("unknown reason"));
        setAvailability(false, tr("the index reports it is unhealthy (%1). "
                                  "Fix: restart ycashd with -reindex-yellowback.").arg(why));
    } else if (!synced) {
        setAvailability(false, tr("the Yellowback index is at height %1 while the chain is at %2 (initial block download or reindex). "
                                  "Actions are disabled until they match.").arg(indexHeight).arg(tipHeight));
    } else {
        setAvailability(true, QString());
    }
    emit infoUpdated();
}

void YellowbackController::refresh(bool force) {
    refreshWallet();        // which wallet the balances belong to: the node may have another one now
    if (!versionOk || !enabled) {
        // It could not answer, or had no Yellowback, when it was last asked: ask again, but not at every refresh
        if (gate != nullptr && vaultSet() && (!lastProbe.isValid() || lastProbe.hasExpired(probeIntervalMs))) probe();
        return;
    }

    call(YellowbackRpc::GETINFO, json(nullptr),
        [=, this](const json& info) {
            applyInfo(info);
            // Also at the same height, where an earlier call has read this block for the last round: saveHeld needs this one's
            if (force || indexHeight != lastRefreshHeight || !balanceRead || !positionsRead) {
                lastRefreshHeight = indexHeight;
                refreshStats();
                refreshActivation();
                refreshBalance();
                refreshPositions();
                refreshClaimable();
                refreshTransactions();
                refreshPrice();
                refreshAttestors();
                refreshSelection();
                refreshPendingClaims();
                refreshAttestorSet();
                refreshVaultInfo();
                refreshClaimOutcomes();
            }
        },
        [=, this](const QString& e) {
            setAvailability(false, tr("yed_getinfo failed: %1").arg(e));
            emit infoUpdated();
        });
}

void YellowbackController::feed(const json& info, const json& stats, const json& activation,
                                const json& balance, const json& positionsArr, const json& claimableArr,
                                const json& transactionsArr) {
    if (!info.is_null())            applyInfo(info);
    if (!stats.is_null())           applyStats(stats);
    if (!activation.is_null())      applyActivation(activation);
    if (!balance.is_null())         applyBalance(balance);
    if (!positionsArr.is_null())    applyPositions(positionsArr);
    if (!claimableArr.is_null())    applyClaimable(claimableArr);
    if (!transactionsArr.is_null()) applyTransactions(transactionsArr);
}

void YellowbackController::feedAttest(const json& price, const json& attestorsArr, const json& selection) {
    if (!price.is_null())        applyPrice(price);
    if (!attestorsArr.is_null()) applyAttestors(attestorsArr);
    if (!selection.is_null())    applySelection(selection);
}

void YellowbackController::feedUpgrade(const json& claimingVaults, const json& attestorSet, const json& vaultInfo) {
    if (!vaultInfo.is_null())      vaultInfoJson = vaultInfo.is_object() ? vaultInfo : json::object();
    if (!claimingVaults.is_null()) applyClaimingVaults(claimingVaults);
    if (!attestorSet.is_null())    applyAttestorSet(attestorSet);
}

// ── rpcversion 5: the vault upgrade, the attestor set, pending claims ─────────────────────

const json& YellowbackController::upgrade() const {
    return YellowbackJson::obj(infoJson, YellowbackRpc::Info::UPGRADE);
}

bool YellowbackController::upgradeActive() const {
    return YellowbackJson::toStr(upgrade(), YellowbackRpc::Upgrade::STATUS) == YellowbackRpc::Upgrade::STATUS_ACTIVE;
}

QString YellowbackController::attestorSetId() const {
    QString id = YellowbackJson::toStr(paramsJson, YellowbackRpc::Params::ATTESTOR_SET_ID);
    return id.isEmpty() ? YellowbackJson::toStr(upgrade(), YellowbackRpc::Upgrade::ATTESTOR_SET_ID) : id;
}

int YellowbackController::claimDelay() const {
    const qint64 d = YellowbackJson::toInt(paramsJson, YellowbackRpc::Params::CLAIM_DELAY, -1);
    return (int)(d >= 0 ? d : YellowbackJson::toInt(upgrade(), YellowbackRpc::Upgrade::CLAIM_DELAY, 0));
}

YellowbackSetMember YellowbackSetMember::fromJson(const json& j) {
    using namespace VaultRpc::Member;
    YellowbackSetMember m;
    m.key          = YellowbackJson::toStr (j, KEY);
    m.status       = YellowbackJson::toStr (j, STATUS);
    m.current      = YellowbackJson::toBool(j, CURRENT);
    m.live         = YellowbackJson::toBool(j, LIVE);
    m.joinHeight   = (int)YellowbackJson::toInt(j, JOIN_HEIGHT);
    m.lastAct      = (int)YellowbackJson::toInt(j, LAST_ACT);
    // bondvalue is YEC (decimal) like every Ycash amount (vault-rpc.md, Conventions)
    m.bondValue    = j.is_object() && j.find(BOND_VALUE) != j.end() && j[BOND_VALUE].is_number()
                         ? (qint64)std::llround(j[BOND_VALUE].get<double>() * 100000000.0) : 0;
    m.bondLocktime = (int)YellowbackJson::toInt(j, BOND_LOCKTIME);
    m.bondFrozen   = YellowbackJson::toBool(j, BOND_FROZEN);
    m.wallet       = YellowbackJson::toBool(j, WALLET);
    return m;
}

QString YellowbackSetMember::describe(int height, int livenessWindow) const {
    if (status != VaultRpc::Member::STATUS_ACTIVE)
        return bondFrozen ? QObject::tr("%1, bond frozen").arg(status) : status;
    if (!current) return QObject::tr("joined at %1, not yet current (maturing)").arg(joinHeight);
    QString s = live ? QObject::tr("current, live (last act at %1)").arg(lastAct)
                     : QObject::tr("current but DORMANT: no act since height %1, beyond the %2-block liveness window").arg(lastAct).arg(livenessWindow);
    if (live && livenessWindow > 0 && height > 0)
        s += QObject::tr("; dormant from height %1 without a heartbeat").arg(lastAct + livenessWindow + 1);
    if (bondFrozen) s += QObject::tr("; bond frozen");
    return s;
}

QList<YellowbackSetMember> YellowbackController::setMembers() const {
    QList<YellowbackSetMember> out;
    if (setJson.is_object() && setJson.find(VaultRpc::Set::MEMBER_LIST) != setJson.end() && setJson[VaultRpc::Set::MEMBER_LIST].is_array())
        for (auto& m : setJson[VaultRpc::Set::MEMBER_LIST]) out.append(YellowbackSetMember::fromJson(m));
    return out;
}

QList<YellowbackSetMember> YellowbackController::walletMembers() const {
    QList<YellowbackSetMember> out;
    for (const auto& m : setMembers()) if (m.wallet) out.append(m);
    return out;
}

bool YellowbackController::isAttestor() const {
    for (const auto& m : walletMembers())
        if (m.status == VaultRpc::Member::STATUS_ACTIVE && m.current && !m.bondFrozen) return true;
    return false;
}

int YellowbackController::setLivenessWindow() const {
    return (int)YellowbackJson::toInt(setJson, VaultRpc::Set::LIVENESS_WINDOW, 0);
}

int YellowbackController::setCancelThreshold() const {
    return (int)YellowbackJson::toInt(setJson, VaultRpc::Set::CANCEL_THRESHOLD, 1);
}

QString YellowbackController::pqpkhScriptFor(const QString& ownerHashHex, int scheme) {
    // TX_PQPKH (quantum spec §2.1, F-1): 0x20 <keyHash:32> OP_1|OP_2 OP_CHECKPQSIG, 35 bytes. ownerHash is
    // printed in byte order (HexStr), so it goes into the script as it is.
    static const QRegularExpression hex64("^[0-9a-fA-F]{64}$");
    if (!hex64.match(ownerHashHex).hasMatch()) return QString();
    if (scheme != YellowbackRpc::PqScheme::SLH_DSA_SHA2_128S && scheme != YellowbackRpc::PqScheme::FN_DSA_512) return QString();
    return "20" % ownerHashHex.toLower() % (scheme == YellowbackRpc::PqScheme::FN_DSA_512 ? "52" : "51") % "c2";
}

// A claim this wallet made: a "claim" row, or a "claimed" row in which this wallet spent YED (the
// node lists a claim of an own vault as "claimed" on both lines; a stranger's claim of an own vault
// is "claimed" too, but this wallet's YED did not move in it).
bool YellowbackController::isOwnClaim(const YellowbackTx& t) {
    using namespace YellowbackRpc::Transaction;
    return t.type == TYPE_CLAIM || (t.type == TYPE_CLAIMED && t.path == "claim" && t.amountCents < 0);
}

void YellowbackController::applyClaimingVaults(const json& arr) {
    claimingJson = arr.is_array() ? arr : json::array();
    if (!positionsJson.empty()) {           // re-merges the intents (and rebuilds the pending claims)
        const bool known = positionsKnown;  // the same rows: no news about them
        applyPositions(positionsJson, positionsRead);
        positionsKnown = known;
    }
    else rebuildPendingClaims();
}

void YellowbackController::rebuildPendingClaims() {
    using namespace YellowbackRpc;
    QSet<QString> myClaims, myVaults;
    for (int i = 0; i < transactions->rowCount(QModelIndex()); i++) {
        const YellowbackTx* t = transactions->txAt(i);
        if (t != nullptr && isOwnClaim(*t)) myClaims.insert(t->txid);
    }
    for (int i = 0; ; i++) {
        const YellowbackPosition* p = positions->positionAt(i);
        if (p == nullptr) break;
        myVaults.insert(p->txid);
    }
    QList<YellowbackPendingClaim> rows;
    for (auto& v : claimingJson) {
        YellowbackPosition vault = YellowbackPosition::fromJson(v);
        if (vault.status != Position::STATUS_CLAIMING) continue;
        for (const auto& in : vault.intents) {
            YellowbackPendingClaim c;
            c.vault = vault;
            c.intent = in;
            c.mineClaim = myClaims.contains(in.txid);
            c.mineVault = myVaults.contains(vault.txid);
            rows.append(c);
        }
    }
    pendingClaims->setNewData(rows, indexHeight);
    emit pendingClaimsUpdated();
}

void YellowbackController::applyAttestorSet(const json& s) {
    setJson = s.is_object() ? s : json::object();
    emit attestorSetUpdated();
}

void YellowbackController::refreshPendingClaims() {
    call(YellowbackRpc::LISTVAULTS, json::array({YellowbackRpc::Position::STATUS_CLAIMING, 1000, 0}),
        [=, this](const json& arr) { applyClaimingVaults(arr); },
        [=, this](const QString& e) { log("yed_listvaults: " + e); });
}

void YellowbackController::refreshAttestorSet() {
    const QString id = attestorSetId();
    if (id.isEmpty()) return;
    call(VaultRpc::SET_GETINFO, json::array({id.toStdString()}),
        [=, this](const json& s) { applyAttestorSet(s); },
        [=, this](const QString& e) { log("set_getinfo: " + e); });
}

void YellowbackController::refreshVaultInfo() {
    call(VaultRpc::VAULT_GETINFO, json(nullptr),
        [=, this](const json& v) { vaultInfoJson = v.is_object() ? v : json::object(); emit infoUpdated(); },
        [=, this](const QString& e) { log("vault_getinfo: " + e); });
}

// The claimant intent is output 0 of the claim (yed_claim); the claim closed exactly one vault
// (yed_gettxinfo.closedVaults). That vault is CLAIMING until the intent is spent: CLAIMED after a
// release, and erased after an attestor cancel, which re-creates it at the cancel's output 0 under
// a new txid (U-23, U-24), so yed_getvault answers vault-not-found for the old one.
void YellowbackController::refreshClaimOutcomes() {
    using namespace YellowbackRpc;
    for (int i = 0; i < transactions->rowCount(QModelIndex()); i++) {
        const YellowbackTx* t = transactions->txAt(i);
        if (t == nullptr || !isOwnClaim(*t) || t->expired || t->height <= 0) continue;
        const QString claimTxid = t->txid;
        if (outcomes.contains(claimTxid) && (outcomes[claimTxid].outcome == "released" || outcomes[claimTxid].outcome == "cancelled")) continue;
        YellowbackClaimOutcome base;
        base.claimTxid = claimTxid;
        base.burnedCents = t->burned;
        base.height = t->height;
        call(GETTXINFO, json::array({claimTxid.toStdString()}),
            [=, this](const json& info) {
                QString vaultTxid;
                if (info.is_object() && info.find(TxInfo::CLOSED_VAULTS) != info.end() && info[TxInfo::CLOSED_VAULTS].is_array() &&
                    !info[TxInfo::CLOSED_VAULTS].empty())
                    vaultTxid = YellowbackJson::toStr(info[TxInfo::CLOSED_VAULTS][0], "txid");
                if (vaultTxid.isEmpty()) return;
                call(GETVAULT, json::array({vaultTxid.toStdString()}),
                    [=, this](const json& v) {
                        YellowbackClaimOutcome o = base;
                        o.vaultTxid = vaultTxid;
                        const QString st = YellowbackJson::toStr(v, Position::STATUS);
                        o.outcome = st == Position::STATUS_CLAIMED ? "released" : st == Position::STATUS_CLAIMING ? "pending" : st;
                        outcomes[claimTxid] = o;
                        emit claimOutcomesUpdated();
                    },
                    [=, this](const QString& e) {
                        if (!e.startsWith(Errors::VAULT_NOT_FOUND)) { log("yed_getvault: " + e); return; }
                        YellowbackClaimOutcome o = base;
                        o.vaultTxid = vaultTxid;
                        o.outcome = "cancelled";
                        outcomes[claimTxid] = o;
                        emit claimOutcomesUpdated();
                    });
            },
            [=, this](const QString& e) { log("yed_gettxinfo: " + e); });
    }
}

void YellowbackController::applyPrice(const json& p) {
    priceJson = p.is_object() ? p : json::object();
    emit priceUpdated();
}

void YellowbackController::applyAttestors(const json& arr) {
    QList<YellowbackAttestor> list;
    if (arr.is_array())
        for (auto& it : arr) list.append(YellowbackAttestor::fromJson(it));
    attestors->setNewData(list, indexHeight);
    emit attestorsUpdated();
}

void YellowbackController::applySelection(const json& s) {
    selectionJson = s.is_object() ? s : json::object();
    emit selectionUpdated();
}

void YellowbackController::refreshPrice() {
    call(YellowbackRpc::GETPRICE, json(nullptr),
        [=, this](const json& p) { applyPrice(p); },
        [=, this](const QString& e) { log("yed_getprice: " + e); });
}

void YellowbackController::refreshAttestors() {
    call(YellowbackRpc::LISTATTESTORS, json(nullptr),
        [=, this](const json& arr) { applyAttestors(arr); },
        [=, this](const QString& e) { log("yed_listattestors: " + e); });
}

void YellowbackController::refreshSelection() {
    // A MINT built now cites refHeightNow() with the empty selector (W9), as yed_estimatecollateral does.
    call(YellowbackRpc::GETSELECTION, json::array({refHeightNow(), ""}),
        [=, this](const json& s) { applySelection(s); },
        [=, this](const QString& e) { log("yed_getselection: " + e); });
}

const json& YellowbackController::attest() const {
    return YellowbackJson::obj(infoJson, YellowbackRpc::Info::ATTEST);
}

qint64 YellowbackController::divergeBpsAttest() const {
    return YellowbackJson::toInt(YellowbackJson::obj(paramsJson, YellowbackRpc::Params::ATTEST),
                                 YellowbackRpc::ParamsAttest::DIVERGE_BPS_ATTEST, 0);
}

// ── v3 attestation layer: banner, selection line, divergence (plan §4.8) ──────────────────

QString YellowbackController::describeAttest(const json& attest) {
    using namespace YellowbackRpc::Attest;
    if (!attest.is_object() || attest.empty()) return QString();
    // `required` false: every bundle-reading rule is vacuous whatever the status says (W15)
    if (!YellowbackJson::toBool(attest, REQUIRED, true))
        return tr("Attestation layer disabled by parameter set: prices come from pool quotes alone.");
    QString status = YellowbackJson::toStr(attest, STATUS);
    if (status == STATUS_UNARMED)
        return tr("UNARMED: prices come from pool quotes alone; %1 attestor(s) seated, the layer arms once enough bonds have matured.")
                   .arg(YellowbackJson::toInt(attest, SEATED_COUNT));
    if (status == STATUS_TRIGGERED)
        return tr("TRIGGERED at %1, arms at %2: from then on every mint and claim carries an attested price.")
                   .arg(YellowbackJson::toInt(attest, TRIGGER_HEIGHT)).arg(YellowbackJson::toInt(attest, ARM_HEIGHT));
    if (status == STATUS_ARMED)
        return tr("ARMED since %1: every mint and claim carries a price both pools and attestors signed off on. "
                  "%2 attestor(s) seated; this node's pool holds fresh attestations from %3 of them.")
                   .arg(YellowbackJson::toInt(attest, ARM_HEIGHT))
                   .arg(YellowbackJson::toInt(attest, SEATED_COUNT)).arg(YellowbackJson::toInt(attest, POOL_FRESH));
    return status;
}

QString YellowbackController::describeSelection(const json& selection) {
    using namespace YellowbackRpc::Selection;
    if (!selection.is_object() || selection.empty()) return QString();
    if (!YellowbackJson::toBool(selection, ARMED)) return QString();
    int selected = selection.find(SELECTED) != selection.end() && selection[SELECTED].is_array() ? (int)selection[SELECTED].size() : 0;
    int reachable = (int)YellowbackJson::toInt(selection, REACHABLE);
    int need = (int)YellowbackJson::toInt(selection, M_SELECT);
    QString line = tr("%1 of %2 selected attestors reachable").arg(reachable).arg(selected);
    if (reachable < need)
        line += tr(" (a mint needs %1: waiting for the subscriber to fill the pool)").arg(need);
    return line;
}

QString YellowbackController::describeDivergence(const json& estimate, qint64 divergeBpsAttest) {
    using namespace YellowbackRpc::Estimate;
    if (YellowbackJson::isNull(estimate, DIVERGENCE_BPS) || divergeBpsAttest <= 0) return QString();
    qint64 bps = YellowbackJson::toInt(estimate, DIVERGENCE_BPS);
    if (bps <= divergeBpsAttest) return QString();
    return tr("the pools' fast median and the attestors disagree by %1 %; minting paused until they agree (they usually do within a fast window)").arg(QString::number(bps / 100.0, 'f', 2));
}

QString YellowbackController::describeDivergenceError(const QString& errorMessage, qint64 divergeBpsAttest) {
    if (!errorMessage.startsWith(YellowbackRpc::Errors::MINT10_DIVERGED)) return QString();
    // The message carries no number the contract fixes; the threshold is what the user can act on.
    return divergeBpsAttest > 0
        ? tr("the pools' fast median and the attestors disagree by more than %1 %; minting paused until they agree").arg(QString::number(divergeBpsAttest / 100.0, 'f', 2))
        : tr("the pools' fast median and the attestors disagree; minting paused until they agree");
}

std::optional<qint64> YellowbackController::protocolPriceMicroUsd() const {
    using namespace YellowbackRpc;
    if (!available || statsJson.empty()) return std::nullopt;
    // rpcversion 5: yed_getactivation is the vault upgrade, the same object as yed_getinfo.upgrade
    const json& up = activationJson.empty() ? upgrade() : activationJson;
    if (YellowbackJson::toStr(up, ActivationInfo::STATUS) != Upgrade::STATUS_ACTIVE) return std::nullopt;
    if (YellowbackJson::isNull(statsJson, Stats::P_FAST)) return std::nullopt;
    const qint64 p = YellowbackJson::toInt(statsJson, Stats::P_FAST);
    return p > 0 ? std::optional<qint64>(p) : std::nullopt;
}

void YellowbackController::pushProtocolPrice() {
    if (auto p = protocolPriceMicroUsd()) Settings::getInstance()->setYellowbackPrice((double)p.value() / 1000000.0);
}

void YellowbackController::applyStats(const json& s) {
    statsJson = s.is_object() ? s : json::object();
    pushProtocolPrice();
    // the Positions page's ratio column is judged at the tip's claim price
    positions->setPrices(YellowbackJson::isNull(statsJson, YellowbackRpc::Stats::P_FAST) ? 0 : YellowbackJson::toInt(statsJson, YellowbackRpc::Stats::P_FAST),
                         YellowbackJson::isNull(statsJson, YellowbackRpc::Stats::P_CLAIM) ? 0 : YellowbackJson::toInt(statsJson, YellowbackRpc::Stats::P_CLAIM));
    emit statsUpdated();
}

void YellowbackController::applyActivation(const json& a) {
    activationJson = a.is_object() ? a : json::object();
    pushProtocolPrice();
    emit statsUpdated();
}

void YellowbackController::applyBalance(const json& b, bool thisRound) {
    confirmed   = YellowbackJson::toInt(b, YellowbackRpc::Balance::CONFIRMED_CENTS);
    unconfirmed = YellowbackJson::toInt(b, YellowbackRpc::Balance::UNCONFIRMED_CENTS);
    // W1: absent on a node from before the DigiByte v9.26.7 follow-ups; then confirmedCents stands in
    spendable   = YellowbackJson::has(b, YellowbackRpc::Balance::SPENDABLE_CENTS) ? YellowbackJson::toInt(b, YellowbackRpc::Balance::SPENDABLE_CENTS) : -1;
    balanceRead  = thisRound;
    balanceKnown = true;
    saveHeld();
    emit balanceUpdated();
}

void YellowbackController::applyPositions(const json& arr, bool thisRound) {
    positionsJson = arr.is_array() ? arr : json::array();
    QList<YellowbackPosition> list;
    for (auto& it : positionsJson) list.append(YellowbackPosition::fromJson(it));
    // Both node lines' yed_listpositions omit `intents` on a CLAIMING row (the wallet-context mirror
    // of VaultToJSON lacks them; yed_getvault and yed_listvaults carry them): take them from the
    // CLAIMING vaults of yed_listvaults
    for (auto& p : list) {
        if (p.status != YellowbackRpc::Position::STATUS_CLAIMING || !p.intents.isEmpty()) continue;
        for (auto& v : claimingJson)
            if (YellowbackJson::toStr(v, YellowbackRpc::Position::TXID) == p.txid &&
                YellowbackJson::toInt(v, YellowbackRpc::Position::VOUT) == p.vout)
                p.intents = YellowbackPosition::fromJson(v).intents;
    }
    positions->setPrices(YellowbackJson::isNull(statsJson, YellowbackRpc::Stats::P_FAST) ? 0 : YellowbackJson::toInt(statsJson, YellowbackRpc::Stats::P_FAST),
                         YellowbackJson::isNull(statsJson, YellowbackRpc::Stats::P_CLAIM) ? 0 : YellowbackJson::toInt(statsJson, YellowbackRpc::Stats::P_CLAIM));
    positions->setNewData(list, indexHeight);
    positionsRead  = thisRound;
    positionsKnown = true;
    saveHeld();
    rebuildPendingClaims();
    emit positionsUpdated();
}

void YellowbackController::applyClaimable(const json& arr) {
    QList<YellowbackClaimable> list;
    if (arr.is_array())
        for (auto& it : arr) list.append(YellowbackClaimable::fromJson(it));
    claimable->setNewData(list, indexHeight);
    emit claimableUpdated();
}

void YellowbackController::applyTransactions(const json& arr) {
    QList<YellowbackTx> list;
    if (arr.is_array())
        for (auto& it : arr) list.append(YellowbackTx::fromJson(it));
    transactions->setNewData(list, indexHeight);
    annotations = stockAnnotationsFor(list);
    rebuildPendingClaims();
    emit transactionsUpdated();
}

QHash<QString, YellowbackTxAnnotation> YellowbackController::stockAnnotationsFor(const QList<YellowbackTx>& txs) {
    QHash<QString, YellowbackTxAnnotation> out;
    for (const YellowbackTx& t : txs) {
        if (t.txid.isEmpty()) continue;
        // plan A6: a two-step action's carrier is a stock row of its own; it moves no YED
        if (!t.carrierTxid.isEmpty() && t.carrierTxid != t.txid && !out.contains(t.carrierTxid))
            out.insert(t.carrierTxid, YellowbackFormat::stockAnnotation(t, true));
        out.insert(t.txid, YellowbackFormat::stockAnnotation(t));
    }
    return out;
}

void YellowbackController::refreshStats() {
    call(YellowbackRpc::GETSTATS, json(nullptr),
        [=, this](const json& s) { applyStats(s); },
        [=, this](const QString& e) { log("yed_getstats: " + e); });
}

void YellowbackController::refreshActivation() {
    call(YellowbackRpc::GETACTIVATION, json(nullptr),
        [=, this](const json& a) { applyActivation(a); },
        [=, this](const QString& e) { log("yed_getactivation: " + e); });
}

void YellowbackController::refreshBalance() {
    const int n = ++balanceCalls;
    call(YellowbackRpc::GETBALANCE, json(nullptr),
        [=, this, round = walletRound](const json& b) { if (n == balanceCalls) applyBalance(b, round == walletRound); },
        [=, this](const QString& e) { log("yed_getbalance: " + e); if (n != balanceCalls) return; balanceKnown = false; emit balanceUpdated(); });
}

void YellowbackController::refreshPositions() {
    const int n = ++positionCalls;
    call(YellowbackRpc::LISTPOSITIONS, json(nullptr),
        [=, this, round = walletRound](const json& arr) { if (n == positionCalls) applyPositions(arr, round == walletRound); },
        [=, this](const QString& e) { log("yed_listpositions: " + e); if (n != positionCalls) return; positionsKnown = false; emit positionsUpdated(); });
}

void YellowbackController::refreshClaimable() {
    call(YellowbackRpc::LISTCLAIMABLE, json(nullptr),
        [=, this](const json& arr) { applyClaimable(arr); },
        [=, this](const QString& e) { log("yed_listclaimable: " + e); });
}

void YellowbackController::refreshTransactions() {
    call(YellowbackRpc::LISTTRANSACTIONS, json::array({200, 0}),
        [=, this](const json& arr) { applyTransactions(arr); },
        [=, this](const QString& e) { log("yed_listtransactions: " + e); });
}

// ── Status banner ─────────────────────────────────────────────────────────────────────────

YellowbackStatus YellowbackController::status() const {
    YellowbackStatus st = describeStatus(available, reason, infoJson, statsJson, activationJson);
    if (gate == nullptr) return st;
    switch (gate->state(FeatureGate::VAULT)) {
        case FeatureGate::State::Active:
            // The node's Yellowback index starts with the first block of the upgrade
            if (!available && versionOk && gate->tipHeight() < gate->height(FeatureGate::VAULT))
                st.headline = tr("The vault upgrade activates with the next block, height %1. Yellowback starts there.").arg(gate->height(FeatureGate::VAULT));
            break;
        case FeatureGate::State::Scheduled: {
            const QString when = tr("The vault upgrade activates at %1. Yellowback starts there; until then every action on these pages is off.")
                                     .arg(gate->countdown(FeatureGate::VAULT));
            // That the index has no block yet is no fault here; a node without Yellowback, or with an RPC
            // version this wallet does not know, is worth saying before the height
            st.headline = versionOk ? when : when + " " + st.headline;
            break;
        }
        case FeatureGate::State::Unknown:
            st.available = false;
            st.headline  = tr("Yellowback: waiting for the node to report its network upgrades.");
            break;
        case FeatureGate::State::NotSet:
            st.available = false;
            st.headline  = holdsFunds()
                ? (heldCents > 0 || heldCollateral > 0
                       ? tr("This wallet holds YED or vaults, but the vault upgrade is not active on this network: they are shown read-only. YED: %1. YEC in vaults: %2.")
                       : tr("This wallet has held YED, but the vault upgrade is not active on this network, so what it holds now is not known here. YED: %1. YEC in vaults: %2.")).arg(balanceSummary(), collateralSummary())
                : tr("The vault upgrade is not scheduled on this network. This page is shown because \"Show upcoming features\" is on in the settings.");
            if (yedUnlocked)
                st.headline += "\n" + tr("This node does not lock the outputs that carry your YED, so an ordinary YEC send could spend one and burn the YED it carries.");
            break;
    }
    return st;
}

// Plan §4.8, banner row, under the vault upgrade (rpcversion 5). Every line is derived from
// contract fields only. The wording follows the upgrade plan's trust statement (§10): the
// Yellowback rules are consensus rules every full node checks; there is no enforcing pool, no
// pause and no abandonment to describe, so the activation, valve, sunset and abandonment lines of
// rpcversion 4 are gone with the fields they read.
YellowbackStatus YellowbackController::describeStatus(bool available, const QString& reason,
                                                      const json& info, const json& stats, const json& activation) {
    using namespace YellowbackRpc;
    YellowbackStatus st;
    st.available = available;
    st.reason    = reason;
    if (!available) {
        st.headline = tr("Yellowback unavailable: %1").arg(reason);
        return st;
    }
    Q_UNUSED(stats);

    const json& up = activation.is_object() && !activation.empty() ? activation : YellowbackJson::obj(info, Info::UPGRADE);
    const QString status = YellowbackJson::toStr(up, Upgrade::STATUS);
    const qint64  at     = YellowbackJson::toInt(up, Upgrade::ACTIVATION_HEIGHT, -1);
    const QString branch = YellowbackJson::toStr(up, Upgrade::BRANCH_ID, "6d5b7a31");
    if (status == Upgrade::STATUS_ACTIVE)
        st.headline = tr("Yellowback rules are Ycash consensus rules since height %1 (the vault upgrade, branch %2): every full node checks them.")
                          .arg(at).arg(branch);
    else if (status == Upgrade::STATUS_PENDING)
        st.headline = tr("The vault upgrade (branch %1) activates at height %2; Yellowback starts there.").arg(branch).arg(at);
    else
        st.headline = tr("Vault upgrade status: %1.").arg(status.isEmpty() ? tr("unknown") : status);

    // H10: the node's own report of the coin locks that keep an ordinary send from burning YED
    if (!YellowbackJson::toBool(info, Info::PROTECTED_BY_INDEX, true))
        st.warnings << tr("This node is not holding your YED outputs locked, so an ordinary YEC send could spend one and burn the YED it carries. "
                          "Check that the node's Yellowback index is healthy.");
    else if (YellowbackJson::toInt(info, Info::LOCKED_OUTPUTS) > 0)
        st.notes << tr("%1 of this wallet's outputs carry YED and are locked by the node, so an ordinary YEC send cannot spend them "
                       "(yed_unlockcoin releases one deliberately).").arg(YellowbackJson::toInt(info, Info::LOCKED_OUTPUTS));

    // The connected node's own quote state, shown only when it can mine (has a payout key)
    const json& miner = YellowbackJson::obj(info, Info::MINER);
    if (YellowbackJson::has(miner, Miner::PAYOUT_ADDRESS)) {
        QString kind = YellowbackJson::toStr(miner, Miner::QUOTE_KIND);
        QString line = tr("This node mines with payout %1: ").arg(describePayee(YellowbackJson::toStr(miner, Miner::PAYOUT_ADDRESS)));
        if (kind == Miner::KIND_QUOTE)
            line += tr("next tag carries a price quote (%1 s old)").arg(YellowbackJson::toInt(miner, Miner::QUOTE_AGE_SECONDS));
        else
            line += tr("next block carries no price quote");
        line += YellowbackJson::toBool(miner, Miner::ELIGIBLE) ? tr("; eligible for pool fees") : tr("; not eligible for pool fees");
        st.notes << line;
    }
    return st;
}

// ── Addresses ─────────────────────────────────────────────────────────────────────────────

QString YellowbackController::addressPrefix() const {
    return p2pkhPrefix();
}

// D-Q-21 (2026-10-10): the mainnet YED prefix on the post-quantum line is "yb" (20-byte 0x1FDD); testnet
// "yt" and regtest "yr" are unchanged. D-9: a PQ YED address adds the scheme letter (ybf/ybs, 3-byte versions
// 0x56AEDE / 0x56B044; pqYedPrefixesOn). The fallback when the node reports no version.
QString YellowbackController::addressPrefixOn(const QString& network) {
    if (network == "test")    return "yt";
    if (network == "regtest") return "yr";
    return "yb";
}

QStringList YellowbackController::pqYedPrefixesOn(const QString& network) {
    const QString p = addressPrefixOn(network);
    return { p + "f", p + "s" };
}

QString YellowbackController::prefixForVersion(const QString& versionHex, int payloadBytes) {
    static const QRegularExpression hex46("^([0-9a-fA-F]{4}|[0-9a-fA-F]{6})$");
    if (!hex46.match(versionHex).hasMatch() || payloadBytes <= 0) return QString();
    // Base58 of version || zero payload || zero checksum: the lowest value of the version's interval
    QByteArray num = QByteArray::fromHex(versionHex.toLatin1());
    num.append(QByteArray(payloadBytes + 4, '\0'));
    static const char* alphabet = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    QString out;
    while (!num.isEmpty()) {
        int rem = 0;
        QByteArray quot;
        for (char c : num) {
            int acc = rem * 256 + (unsigned char)c;
            if (!quot.isEmpty() || acc / 58 != 0) quot.append((char)(acc / 58));
            rem = acc % 58;
        }
        out.prepend(QChar(alphabet[rem]));
        num = quot;
    }
    return out.left(versionHex.size() / 2);
}

static QString reportedPrefix(const json& obj, const char* key, int payloadBytes, const QString& fallback) {
    const QString p = YellowbackController::prefixForVersion(YellowbackJson::toStr(obj, key), payloadBytes);
    return p.isEmpty() ? fallback : p;
}

// rpcversion 9 (D-9): a PQ version is an object {"1": hex, "2": hex}, one 3-byte version per scheme over a
// 32-byte key hash. The prefixes of every well-formed entry, else the compiled-in ones.
static QStringList reportedPqPrefixes(const json& obj, const char* key, const QStringList& fallback) {
    QStringList out;
    const auto f = obj.is_object() ? obj.find(key) : obj.end();
    if (f != obj.end() && f->is_object()) {
        for (auto it = f->begin(); it != f->end(); ++it) {
            const QString hex = it->is_string() ? QString::fromStdString(it->get<std::string>()) : QString();
            const QString p = hex.size() == 6 ? YellowbackController::prefixForVersion(hex, 32) : QString();
            if (!p.isEmpty()) out << p;
        }
    }
    return out.isEmpty() ? fallback : out;
}

QString YellowbackController::p2pkhPrefix() const {
    return reportedPrefix(paramsJson, YellowbackRpc::Params::ADDRESS_VERSION, 20, addressPrefixOn(net));
}

QStringList YellowbackController::pqPrefixes() const {
    return reportedPqPrefixes(paramsJson, YellowbackRpc::Params::PQ_ADDRESS_VERSION, pqYedPrefixesOn(net));
}

QStringList YellowbackController::plainPqPrefixes() const {
    return reportedPqPrefixes(YellowbackJson::obj(paramsJson, YellowbackRpc::Params::PQ), YellowbackRpc::ParamsPq::PLAIN_ADDRESS_VERSION, pqYecPrefixesOn(net));
}

QString YellowbackController::plainPqPrefix() const {
    return plainPqPrefixes().value(0).left(2);
}

static bool startsWithAny(const QString& a, const QStringList& prefixes) {
    for (const QString& p : prefixes) if (!p.isEmpty() && a.startsWith(p)) return true;
    return false;
}

// A first filter before yed_validateaddress, which stays the authority. A Yellowback address is
// Base58Check of a 2-byte version and a 20-byte key id (35 characters, P2PKH) or, since rpcversion 9
// (D-9), of a 3-byte version per scheme and a 32-byte key hash (53 characters, quantum spec §4.1; the
// third character names the scheme). Every other length is refused, so a 36-52 or 54+ character string
// never reaches the node, and so is the pre-D-9 53-character form (yb5..., yr2...).
bool YellowbackController::looksLikeYellowbackAddressWith(const QString& p2pkh, const QStringList& pq, const QString& addr) {
    QString a = addr.trimmed();
    if (a.length() == P2PKH_ADDRESS_LENGTH) { if (!a.startsWith(p2pkh)) return false; }
    else if (a.length() == PQ_ADDRESS_LENGTH) { if (!startsWithAny(a, pq)) return false; }
    else return false;
    static const QRegularExpression base58("^[1-9A-HJ-NP-Za-km-z]+$");
    return base58.match(a).hasMatch();
}

bool YellowbackController::looksLikeYellowbackAddressOn(const QString& network, const QString& addr) {
    return looksLikeYellowbackAddressWith(addressPrefixOn(network), pqYedPrefixesOn(network), addr);
}

bool YellowbackController::looksLikeYellowbackAddress(const QString& addr) const {
    return looksLikeYellowbackAddressWith(p2pkhPrefix(), pqPrefixes(), addr);
}

bool YellowbackController::isPqYellowbackAddress(const QString& addr) const {
    return looksLikeYellowbackAddress(addr) && addr.trimmed().length() == PQ_ADDRESS_LENGTH;
}

// D-Q-20: a plain-YEC post-quantum address (the node encodes it for its PQ coins, e.g. a vault owner's
// residual): "sqf"/"sqs", "tqf"/"tqs", "rqf"/"rqs" (D-9), 53 characters. It holds YEC, never YED, so the
// Yellowback tab only displays it.
QString YellowbackController::pqYecPrefixOn(const QString& network) {
    if (network == "test")    return "tq";
    if (network == "regtest") return "rq";
    return "sq";
}

QStringList YellowbackController::pqYecPrefixesOn(const QString& network) {
    const QString p = pqYecPrefixOn(network);
    return { p + "f", p + "s" };
}

bool YellowbackController::isPqYecAddressOn(const QString& network, const QString& addr) {
    QString a = addr.trimmed();
    if (a.length() != PQ_ADDRESS_LENGTH) return false;
    if (!startsWithAny(a, pqYecPrefixesOn(network))) return false;
    static const QRegularExpression base58("^[1-9A-HJ-NP-Za-km-z]+$");
    return base58.match(a).hasMatch();
}

QString YellowbackController::describePayee(const QString& addr) {
    const QString a = addr.trimmed();
    // The scheme letter, third character: f FN-DSA-512, s SLH-DSA-SHA2-128s, b Bonsai, k a shared address (Falcon keys)
    static const QRegularExpression pq("^[str]q([fsbk])[1-9A-HJ-NP-Za-km-z]{50}$");
    const QRegularExpressionMatch m = pq.match(a);
    if (!m.hasMatch()) return addr;
    static const QHash<QString, QString> schemes = {
        { "f", QStringLiteral("FN-DSA-512") },
        { "s", QStringLiteral("SLH-DSA-SHA2-128s") },
        { "b", QStringLiteral("Bonsai") },
        { "k", QStringLiteral("shared, FN-DSA-512") },
    };
    return tr("%1 (post-quantum, %2)").arg(a, schemes.value(m.captured(1)));
}

bool YellowbackController::isPqYecAddress(const QString& addr) const {
    QString a = addr.trimmed();
    if (a.length() != PQ_ADDRESS_LENGTH || !startsWithAny(a, plainPqPrefixes())) return false;
    static const QRegularExpression base58("^[1-9A-HJ-NP-Za-km-z]+$");
    return base58.match(a).hasMatch();
}

bool YellowbackController::isShieldedAddress(const QString& addr) const {
    QString a = addr.trimmed();
    // Ycash: s1.../s3... transparent, ys.../ytestsapling... Sapling, z... Sprout, and (D-Q-20) the plain-YEC
    // post-quantum sq.../tq.../rq.... None can hold YED.
    if (isPqYecAddress(a)) return true;
    return a.startsWith("s1") || a.startsWith("s3") || a.startsWith("ys") ||
           a.startsWith("ytestsapling") || a.startsWith("z");
}

double YellowbackController::yecBalance() const {
    if (rpc == nullptr) return 0.0;
    double total = 0.0;
    auto balances = rpc->getModel()->getAllBalances();
    for (auto it = balances.constBegin(); it != balances.constEnd(); ++it)
        // rpcversion 7: a post-quantum coin (an owner's residual, sq.../tq.../rq...) funds a mint like any
        // transparent coin: the node's builders select and sign it (quantum spec §3.3)
        if (Settings::isTAddress(it.key()) || Settings::isPQTAddress(it.key())) total += it.value();
    return total;
}

double YellowbackController::confirmedYecIn(const QList<UnspentOutput>& utxos, const QString& source) {
    double total = 0.0;
    for (const UnspentOutput& u : utxos) {
        if (u.confirmations < 1 || !u.spendable) continue;   // the node's builders take confirmed coins only
        const bool match = source.isEmpty() ? (Settings::isTAddress(u.address) || Settings::isPQTAddress(u.address)) : u.address == source;
        if (match) total += u.amount.toDouble();
    }
    return total;
}

double YellowbackController::confirmedYecAt(const QString& source) const {
    if (rpc == nullptr) return 0.0;
    return confirmedYecIn(rpc->getModel()->getUTXOs(), source);
}

double YellowbackController::yecBalanceAt(const QString& source) const {
    if (source.isEmpty()) return yecBalance();
    if (rpc == nullptr) return 0.0;
    return rpc->getModel()->getAllBalances().value(source, 0.0);
}

QList<QPair<QString, double>> YellowbackController::saplingAddresses() const {
    QList<QPair<QString, double>> out;
    if (rpc == nullptr) return out;
    auto balances = rpc->getModel()->getAllBalances();
    for (const QString& a : rpc->getModel()->getAllZAddresses()) {
        if (!Settings::getInstance()->isSaplingAddress(a)) continue;   // Sprout cannot fund or receive (plan I2)
        out.append(qMakePair(a, balances.value(a, 0.0)));
    }
    std::sort(out.begin(), out.end(), [](const QPair<QString, double>& x, const QPair<QString, double>& y) { return x.second > y.second; });
    return out;
}

QList<QPair<QString, double>> YellowbackController::transparentAddresses() const {
    QList<QPair<QString, double>> out;
    if (rpc == nullptr) return out;
    auto balances = rpc->getModel()->getAllBalances();
    for (const QString& a : rpc->getModel()->getAllTAddresses()) {
        if (!Settings::isTAddress(a)) continue;
        out.append(qMakePair(a, balances.value(a, 0.0)));
    }
    std::sort(out.begin(), out.end(), [](const QPair<QString, double>& x, const QPair<QString, double>& y) { return x.second > y.second; });
    return out;
}

// ── Protocol parameters ───────────────────────────────────────────────────────────────────

// MIN_MINT / MIN_OUTPUT are §3.1 constants the contract does not report; the compiled-in values stand
// (the node refuses out-of-range amounts anyway). rpcversion 8 (D-Q-24): MAX_MINT is params.maxMintCents,
// $100,000 on every network (hardening H-12's $2,500 launch guard is reversed).
qint64 YellowbackController::minMintCents() const   { return YellowbackRpc::MIN_MINT_CENTS; }
qint64 YellowbackController::maxMintCents() const   { return maxMintCentsIn(paramsJson); }
qint64 YellowbackController::minOutputCents() const { return YellowbackRpc::MIN_OUTPUT_CENTS; }
int    YellowbackController::refLag() const         { return (int)YellowbackJson::toInt(paramsJson, YellowbackRpc::Params::REF_LAG, 0); }
int    YellowbackController::refWindow() const      { return (int)YellowbackJson::toInt(paramsJson, YellowbackRpc::Params::REF_WINDOW, 0); }
int    YellowbackController::grace() const          { return (int)YellowbackJson::toInt(paramsJson, YellowbackRpc::Params::GRACE, 0); }

QList<YellowbackController::TermClass> YellowbackController::termClasses() const {
    using namespace YellowbackRpc;
    QList<TermClass> out;
    if (!paramsJson.is_object() || paramsJson.find(Params::CLASSES) == paramsJson.end() || !paramsJson[Params::CLASSES].is_array())
        return out;
    for (auto& c : paramsJson[Params::CLASSES]) {
        TermClass t;
        t.name         = YellowbackJson::toStr(c, ParamClass::CLASS);
        t.minBlocks    = (int)YellowbackJson::toInt(c, ParamClass::MIN_BLOCKS);
        t.maxBlocks    = (int)YellowbackJson::toInt(c, ParamClass::MAX_BLOCKS);
        t.baseRatioBps = YellowbackJson::toInt(c, ParamClass::BASE_RATIO_BPS);
        out.append(t);
    }
    return out;
}

// ── Mint gate ─────────────────────────────────────────────────────────────────────────────

// Before the network comes to the upgrade there is no YED and no vault. A node that is syncing may be
// below a height that the network has passed, and after a reorganisation below it a record, or the wallet
// itself, tells of them.
bool YellowbackController::nothingBeforeUpgrade() const {
    return gate != nullptr && gate->state(FeatureGate::VAULT) == FeatureGate::State::Scheduled && gate->blocksLeft(FeatureGate::VAULT) > 0
           && walletAnswered && !yedHeld && !holdsFunds();
}

QString YellowbackController::lastSeen(const QString& amount) const {
    return (gate == nullptr || gate->state(FeatureGate::VAULT) != FeatureGate::State::NotSet ? tr("last seen %1 at height %2") : tr("last seen %1 at height %2; read-only")).arg(amount).arg(heldHeight);
}

QString YellowbackController::unknownAmount() const {
    if (yedHeld) return tr("unknown (this wallet has held YED)");
    if (gate != nullptr && gate->state(FeatureGate::VAULT) == FeatureGate::State::NotSet && walletAnswered && !holdsFunds())
        return tr("not scheduled on this network");
    if (catchingUp()) return tr("unknown (%1)").arg(whyCatchingUp());
    return tr("unknown");
}

QString YellowbackController::balanceSummary() const {
    const bool live = balanceIsLive();
    if (!live && !nothingBeforeUpgrade())
        return heldCents >= 0 && (vaultSet() || holdsFunds()) ? lastSeen(YellowbackFormat::cents(heldCents) % tr(" YED")) : unknownAmount();
    QString line = YellowbackFormat::cents(live ? confirmed : 0) % tr(" YED");
    if (live && unconfirmed != 0) line += tr(" (%1 unconfirmed)").arg(YellowbackFormat::cents(unconfirmed));
    if (!vaultActive())           line += tr(" (from height %1)").arg(gate->height(FeatureGate::VAULT));
    if (catchingUp()) line += tr(" (so far: %1)").arg(whyCatchingUp());
    return line;
}

qint64 YellowbackController::activeCollateral(int* vaults) const {
    return collateralWhere(vaults, [](const QString& s) { return s == YellowbackRpc::Position::STATUS_ACTIVE; });
}

qint64 YellowbackController::otherCollateral() const {
    return collateralWhere(nullptr, [](const QString& s) { return s == YellowbackRpc::Position::STATUS_VOID || s == YellowbackRpc::Position::STATUS_CLAIMING; });
}

qint64 YellowbackController::collateralWhere(int* vaults, bool (*wanted)(const QString& status)) const {
    qint64 zat = 0; int n = 0;
    for (int i = 0; ; i++) {
        const YellowbackPosition* p = positions->positionAt(i);
        if (p == nullptr) break;
        if (wanted(p->status)) { zat += p->collateralZat; n++; }
    }
    if (vaults != nullptr) *vaults = n;
    return zat;
}

QString YellowbackController::collateralSummary() const {
    using namespace YellowbackRpc;
    const bool live = positionsAreLive();
    if (!live && !nothingBeforeUpgrade())
        return heldCollateral >= 0 && (vaultSet() || holdsFunds()) ? lastSeen(YellowbackFormat::zec(heldCollateral)) : unknownAmount();
    int vaults = 0;
    const qint64 zat   = live ? activeCollateral(&vaults) : 0;
    const qint64 other = live ? otherCollateral() : 0;
    const QString also = (other > 0 ? tr(" (+ %1 in vaults that are void or being claimed)").arg(YellowbackFormat::zec(other)) : QString())
                         % (catchingUp() ? tr(" (so far: %1)").arg(whyCatchingUp()) : QString());
    if (vaults == 0) return tr("none (no active vault)") % also;
    QString line = tr("%1 in %2 active vault(s)").arg(YellowbackFormat::zec(zat)).arg(vaults);   // zec() carries the unit
    // its dollar value at the mint price, when the node has one
    if (!statsJson.empty() && !YellowbackJson::isNull(statsJson, Stats::P_MINT)) {
        const long double usd = (long double)zat / 100000000.0L * (long double)YellowbackJson::toInt(statsJson, Stats::P_MINT) / 1000000.0L;
        line += tr(" (about %1 at the mint price)").arg(YellowbackFormat::cents((qint64)(usd * 100)));
    }
    return line % also;
}

QStringList YellowbackController::mintableClasses() const {
    using namespace YellowbackRpc;
    if (statsJson.empty()) return QStringList();
    if (YellowbackJson::has(statsJson, Stats::MINTABLE_CLASSES)) return YellowbackJson::strings(statsJson, Stats::MINTABLE_CLASSES);
    // a node from before W16: every class while minting is open, none otherwise
    QStringList all;
    if (YellowbackJson::toBool(statsJson, Stats::MINTING_ALLOWED, false)) for (const auto& c : termClasses()) all << c.name;
    return all;
}

bool YellowbackController::softSupplyCap() const {
    return YellowbackJson::has(infoJson, YellowbackRpc::Info::SUPPLY_CAP_REACHED);
}

bool YellowbackController::supplyCapReached() const {
    return softSupplyCap() && YellowbackJson::toBool(infoJson, YellowbackRpc::Info::SUPPLY_CAP_REACHED, false);
}

// The restrictions a mint can pass when its class reaches the recapitalisation floor: GLOBAL_RATIO
// alone (W16), the supply cap with no halt bit (W20), or both, with at least one class at or above
// the floor. Every other halt still stops every mint; so does the cap on a node from before W20.
static bool recapOnly(const json& stats, const QStringList& mintable, bool capReached) {
    using namespace YellowbackRpc;
    if (mintable.isEmpty()) return false;
    QStringList halts = YellowbackJson::strings(stats, Stats::HALT_MASK);
    if (halts.size() == 1 && halts.first() == Stats::HALT_GLOBAL_RATIO) return true;
    return halts.isEmpty() && capReached;
}

// "YED in circulation ($X) has reached the supply cap ($Y, Z % of issued YEC value)"
static QString capPhrase(const json& stats, const json& params) {
    using namespace YellowbackRpc;
    return QObject::tr("YED in circulation (%1) has reached the supply cap (%2, %3 of issued YEC value)")
        .arg(YellowbackFormat::cents(YellowbackJson::toInt(stats, Stats::SUPPLY_CENTS)))
        .arg(YellowbackJson::isNull(stats, Stats::SUPPLY_CAP_CENTS) ? QObject::tr("undefined") : YellowbackFormat::cents(YellowbackJson::toInt(stats, Stats::SUPPLY_CAP_CENTS)))
        .arg(YellowbackFormat::bpsAsPercent(YellowbackJson::toInt(params, Params::SUPPLY_CAP_BPS)));
}

QString YellowbackController::mintLimit() const {
    using namespace YellowbackRpc;
    if (!available || statsJson.empty()) return QString();
    const QStringList mintable = mintableClasses();
    const bool cap = supplyCapReached();
    if (!recapOnly(statsJson, mintable, cap)) return QString();
    const bool ratio = YellowbackJson::strings(statsJson, Stats::HALT_MASK).contains(Stats::HALT_GLOBAL_RATIO);
    const QString globalRatio = YellowbackJson::isNull(statsJson, Stats::GLOBAL_RATIO_BPS) ? tr("undefined") : YellowbackFormat::bpsAsPercent(YellowbackJson::toInt(statsJson, Stats::GLOBAL_RATIO_BPS));
    const QString haltFloor = YellowbackFormat::bpsAsPercent(YellowbackJson::toInt(paramsJson, Params::GLOBAL_RATIO_HALT_BPS, 25000));
    const QString recapFloor = YellowbackFormat::bpsAsPercent(YellowbackJson::toInt(paramsJson, Params::RECAP_RATIO_BPS, 50000));
    if (ratio && cap)
        return tr("Minting is limited: the system-wide collateral ratio is %1, below its %2 floor, and %3. "
                  "Only class %4 can mint until both clear, because its minimum ratio reaches the %5 recapitalisation floor; "
                  "every such mint raises the ratio and is heavily over-collateralised.")
            .arg(globalRatio).arg(haltFloor).arg(capPhrase(statsJson, paramsJson)).arg(mintable.join(tr(" or "))).arg(recapFloor);
    if (cap)
        return tr("Minting is limited: %1. Only class %2 can mint above the cap, because its minimum ratio reaches the %3 floor; "
                  "such mints are heavily over-collateralised.")
            .arg(capPhrase(statsJson, paramsJson)).arg(mintable.join(tr(" or "))).arg(recapFloor);
    return tr("Minting is limited: the system-wide collateral ratio is %1, below its %2 floor. "
              "Only class %3 can mint until it recovers, because its minimum ratio reaches the %4 recapitalisation floor; "
              "every such mint raises the ratio.")
        .arg(globalRatio).arg(haltFloor).arg(mintable.join(tr(" or "))).arg(recapFloor);
}

QString YellowbackController::mintBlocker(qint64 cents, const QString& termClass) const {
    using namespace YellowbackRpc;
    if (!available) return reason;
    if (statsJson.empty()) return tr("Waiting for yed_getstats.");

    // H-1: on a network that requires it, no mint is built while the layer is not ARMED (the node
    // refuses mintpol-unarmed; mintableClasses is empty), whatever else the halt mask says
    if (mintRequiresArmed() && !isArmed())
        return tr("Minting is paused until the attestation layer is ARMED (%1): on this network every mint needs an attested price, "
                  "and a mint without one would be VOID (mint-halted-unarmed).").arg(describeAttest(attest()));

    const QStringList mintable = mintableClasses();
    const bool cap = supplyCapReached();
    const bool limited = recapOnly(statsJson, mintable, cap);
    const qint64 recap = YellowbackJson::toInt(paramsJson, Params::RECAP_RATIO_BPS, 50000);
    QStringList halts = YellowbackJson::strings(statsJson, Stats::HALT_MASK);
    if (!halts.isEmpty() && !limited) {
        QStringList lines;
        for (const QString& h : halts) lines << YellowbackFormat::haltReason(h);
        // When it ends, not only why (the owner found the wait "awkward" without it): the divergence
        // halt clears by itself within the slow window; the global-ratio one when the ratio recovers
        if (halts.contains(Stats::HALT_DIVERGENCE)) {
            const int slow = YellowbackJson::has(paramsJson, Params::WINDOWS) ? (int)YellowbackJson::toInt(paramsJson[Params::WINDOWS], "slow", 64) : 64;
            lines << tr("The divergence clears by itself once the price windows agree again, within %1 of the last big move.")
                         .arg(YellowbackFormat::blocksAndDuration(slow));
        }
        if (halts.contains(Stats::HALT_GLOBAL_RATIO)) {
            QStringList recapClasses;
            for (const auto& c : termClasses()) if (c.baseRatioBps >= recap) recapClasses << c.name;
            lines << tr("The global ratio recovers as the price rises or as vaults are redeemed and claimed; once it is the only halt left, class %1 can mint again and each such mint raises it.")
                         .arg(recapClasses.isEmpty() ? QString("A") : recapClasses.join(tr(" or ")));
        }
        return tr("Minting is paused. ") % lines.join(" ");
    }
    if (limited && !termClass.isEmpty() && !mintable.contains(termClass)) {
        const bool ratio = halts.contains(Stats::HALT_GLOBAL_RATIO);
        const QString globalRatio = YellowbackJson::isNull(statsJson, Stats::GLOBAL_RATIO_BPS) ? tr("undefined") : YellowbackFormat::bpsAsPercent(YellowbackJson::toInt(statsJson, Stats::GLOBAL_RATIO_BPS));
        const QString haltFloor = YellowbackFormat::bpsAsPercent(YellowbackJson::toInt(paramsJson, Params::GLOBAL_RATIO_HALT_BPS, 25000));
        const QString capCents = YellowbackJson::isNull(statsJson, Stats::SUPPLY_CAP_CENTS) ? tr("undefined") : YellowbackFormat::cents(YellowbackJson::toInt(statsJson, Stats::SUPPLY_CAP_CENTS));
        if (ratio && cap)
            return tr("Class %1 cannot mint while the system-wide collateral ratio (%2) is below its %3 floor and YED in circulation (%4) is at the supply cap (%5): "
                      "only class %6 can, because its minimum ratio reaches the %7 recapitalisation floor. Choose that lock length, or wait for both to clear.")
                .arg(termClass).arg(globalRatio).arg(haltFloor)
                .arg(YellowbackFormat::cents(YellowbackJson::toInt(statsJson, Stats::SUPPLY_CENTS))).arg(capCents)
                .arg(mintable.join(tr(" or "))).arg(YellowbackFormat::bpsAsPercent(recap));
        if (cap)
            return tr("Class %1 cannot mint while YED in circulation (%2) is at the supply cap (%3): above the cap only class %4 can, "
                      "because its minimum ratio reaches the %5 floor. Choose that lock length, or wait for redemptions or a higher YEC price to make room.")
                .arg(termClass).arg(YellowbackFormat::cents(YellowbackJson::toInt(statsJson, Stats::SUPPLY_CENTS))).arg(capCents)
                .arg(mintable.join(tr(" or "))).arg(YellowbackFormat::bpsAsPercent(recap));
        return tr("Class %1 cannot mint while the system-wide collateral ratio (%2) is below its %3 floor: only class %4 can, "
                  "because its minimum ratio reaches the %5 recapitalisation floor. Choose that lock length, or wait for the ratio to recover.")
            .arg(termClass).arg(globalRatio).arg(haltFloor)
            .arg(mintable.join(tr(" or ")))
            .arg(YellowbackFormat::bpsAsPercent(recap));
    }
    if (!limited && !YellowbackJson::toBool(statsJson, Stats::MINTING_ALLOWED, true)) {
        // No halt bit, yet not allowed: the supply cap has no room (mintpol-cap)
        if (YellowbackJson::has(statsJson, Stats::SUPPLY_CAP_CENTS)) {
            QString line = tr("Minting is paused: the supply cap (%1) is reached with %2 in circulation.")
                    .arg(YellowbackFormat::cents(YellowbackJson::toInt(statsJson, Stats::SUPPLY_CAP_CENTS)))
                    .arg(YellowbackFormat::cents(YellowbackJson::toInt(statsJson, Stats::SUPPLY_CENTS)));
            // W20: above the cap a class at or over the floor could mint, but none reaches it now
            if (cap) line += tr(" No term class reaches the %1 floor a mint above the cap needs.").arg(YellowbackFormat::bpsAsPercent(recap));
            return line;
        }
        return tr("Minting is paused (yed_getstats reports mintingAllowed = false).");
    }

    if (cents > 0) {
        if (cents < minMintCents() || cents > maxMintCents())
            return tr("A mint must be between %1 and %2.")
                    .arg(YellowbackFormat::cents(minMintCents())).arg(YellowbackFormat::cents(maxMintCents()));
        // rpcversion 8 (MINT-6b, D-Q-23a): one mint's debt is at most max(10 % of the supply cap, $10,000)
        const qint64 maxVault = maxVaultCentsIn(paramsJson);
        if (maxVault >= 0 && cents > maxVault)
            return tr("One mint may create at most %1 of YED now (a tenth of the supply cap, never less than %2): split the amount over several vaults (mint-vault-share).")
                    .arg(YellowbackFormat::cents(maxVault))
                    .arg(YellowbackFormat::cents(YellowbackJson::toInt(YellowbackJson::obj(paramsJson, Params::SUPPLY_CAP), ParamsSupplyCap::VAULT_SHARE_FLOOR_CENTS, 1000000)));
        if (YellowbackJson::has(statsJson, Stats::SUPPLY_CAP_CENTS)) {
            qint64 capC   = YellowbackJson::toInt(statsJson, Stats::SUPPLY_CAP_CENTS);
            qint64 supply = YellowbackJson::toInt(statsJson, Stats::SUPPLY_CENTS);
            if (supply + cents > capC) {
                if (!softSupplyCap())   // a node from before W20: the cap is a ceiling
                    return tr("Minting %1 would exceed the supply cap (%2 of %3 in circulation).")
                            .arg(YellowbackFormat::cents(cents)).arg(YellowbackFormat::cents(supply)).arg(YellowbackFormat::cents(capC));
                // W20 (MINT-6 amended): above the cap only a class whose minimum ratio after the
                // volatility multiplier reaches the recapitalisation floor is accepted
                const qint64 sigma = YellowbackJson::toInt(statsJson, Stats::SIGMA_MULT_BPS, 10000);
                QStringList above;
                for (const auto& c : termClasses()) if (c.baseRatioBps * sigma / 10000 >= recap) above << c.name;
                const bool ok = termClass.isEmpty() ? !above.isEmpty() : above.contains(termClass);
                if (!ok) {
                    const QString what = termClass.isEmpty() ? tr("Minting %1").arg(YellowbackFormat::cents(cents))
                                                             : tr("Minting %1 in class %2").arg(YellowbackFormat::cents(cents)).arg(termClass);
                    if (above.isEmpty())
                        return tr("%1 would take YED in circulation above the supply cap (%2 of %3), and no term class reaches the %4 floor a mint above the cap needs.")
                                .arg(what).arg(YellowbackFormat::cents(supply)).arg(YellowbackFormat::cents(capC)).arg(YellowbackFormat::bpsAsPercent(recap));
                    return tr("%1 would take YED in circulation above the supply cap (%2 of %3): above the cap only class %4 can mint, "
                              "because its minimum ratio reaches the %5 floor. %6")
                            .arg(what).arg(YellowbackFormat::cents(supply)).arg(YellowbackFormat::cents(capC))
                            .arg(above.join(tr(" or "))).arg(YellowbackFormat::bpsAsPercent(recap))
                            .arg(capC - supply >= minMintCents()
                                 ? tr("Choose that lock length, or mint at most %1.").arg(YellowbackFormat::cents(capC - supply))
                                 : tr("Choose that lock length."));
                }
            }
        }
    }
    return QString();
}

// ── Typed calls ───────────────────────────────────────────────────────────────────────────

// rpcversion 7: the holder type is named explicitly (receiveAddressTypeFor), never "pqowner" (C-10)
void YellowbackController::getNewAddress(OkFn ok, ErrFn onError, const QString& label) {
    const std::string type = receiveAddressTypeFor(paramsJson).toStdString();
    if (label.isEmpty()) { call(YellowbackRpc::GETNEWADDRESS, json::array({type}), ok, onError); return; }
    // W8 (DigiByte v9.26.7 5539554c): the label is kept in wallet.dat by a node that takes it; one from before
    // refuses the extra argument, and the address is created without it (the client address book keeps the label)
    call(YellowbackRpc::GETNEWADDRESS, json::array({type, label.toStdString()}), ok,
        [=, this](const QString& e) {
            if (isIndexUnhealthy(e)) { if (onError) onError(e); return; }
            call(YellowbackRpc::GETNEWADDRESS, json::array({type}), ok, onError);
        });
}

void YellowbackController::listAddresses(bool includeEmpty, OkFn ok, ErrFn err) {
    call(YellowbackRpc::LISTADDRESSES, json::array({includeEmpty}), ok, err);
}

QList<YellowbackAddress> YellowbackController::pastAddresses(const json& nodeRows, const QList<QPair<QString, QString>>& book,
                                                             std::function<bool(const QString&)> isYed) {
    QList<YellowbackAddress> out;
    auto bookLabel = [&](const QString& addr) {
        for (const auto& e : book) if (e.second == addr) return e.first;
        return QString();
    };
    if (nodeRows.is_array()) {
        for (const auto& r : nodeRows) {
            YellowbackAddress a = YellowbackAddress::fromJson(r);
            if (a.address.isEmpty()) continue;
            if (a.label.isEmpty()) a.label = bookLabel(a.address);
            out.append(a);
        }
        std::stable_sort(out.begin(), out.end(), [](const YellowbackAddress& x, const YellowbackAddress& y) { return x.lastUsed > y.lastUsed; });
        return out;
    }
    // An older node: the addresses this wallet labelled, from its own address book (no balances, no activity)
    QSet<QString> seen;
    for (const auto& e : book) {
        if (seen.contains(e.second) || !(isYed ? isYed(e.second) : true)) continue;
        seen.insert(e.second);
        YellowbackAddress a;
        a.address = e.second;
        a.label   = e.first;
        out.append(a);
    }
    return out;
}

void YellowbackController::estimateSend(const QString& addr, qint64 cents, OkFn ok, ErrFn err) {
    json recipients = json::object();
    recipients[addr.toStdString()] = cents;
    call(YellowbackRpc::ESTIMATESEND, json::array({recipients}), ok, err);
}

QString YellowbackController::describeSendEstimate(const json& e, qint64 minOut) {
    using namespace YellowbackRpc;
    if (YellowbackJson::toBool(e, EstimateSend::WORKABLE, true)) return QString();
    const QString id = YellowbackJson::toStr(e, EstimateSend::ERROR);
    const qint64 spendableCents = YellowbackJson::toInt(e, EstimateSend::SPENDABLE_CENTS, -1);
    const json& alt = YellowbackJson::obj(e, EstimateSend::ALTERNATIVES);
    const bool hasBelow = YellowbackJson::has(alt, EstimateSendAlternatives::BELOW), hasAbove = YellowbackJson::has(alt, EstimateSendAlternatives::ABOVE);
    QString text;
    if (id.startsWith(Errors::INSUFFICIENT_YED))
        text = spendableCents >= 0
            ? tr("Only %1 of YED is spendable now: YED your own unconfirmed transactions have spent is not counted, and their change counts once it confirms.").arg(YellowbackFormat::cents(spendableCents))
            : tr("This wallet's spendable YED is below the amount.");
    else if (id.startsWith(Errors::CHANGE_FLOOR))
        text = tr("No choice of your YED coins sends exactly this amount: the change would be below the %1 minimum output (change must be zero or at least %1).")
                   .arg(YellowbackFormat::cents(minOut));
    else
        text = tr("The node would refuse this transfer: %1").arg(id.isEmpty() ? tr("(no reason given)") : id);
    if (hasBelow && hasAbove)
        text += " " % tr("Amounts that work: %1 or %2.").arg(YellowbackFormat::cents(YellowbackJson::toInt(alt, EstimateSendAlternatives::BELOW)))
                                                       .arg(YellowbackFormat::cents(YellowbackJson::toInt(alt, EstimateSendAlternatives::ABOVE)));
    else if (hasBelow)
        text += " " % tr("The nearest amount that works: %1.").arg(YellowbackFormat::cents(YellowbackJson::toInt(alt, EstimateSendAlternatives::BELOW)));
    else if (hasAbove)
        text += " " % tr("The nearest amount that works: %1.").arg(YellowbackFormat::cents(YellowbackJson::toInt(alt, EstimateSendAlternatives::ABOVE)));
    return text;
}

QString YellowbackController::sendFeeLine(const json& e) {
    // DigiByte v9.26.7 65744b63: the fee is named in the coin that pays it
    if (YellowbackJson::has(e, YellowbackRpc::EstimateSend::NETWORK_FEE_ZAT))
        return tr("Network fee: about %1, paid from your transparent YEC (YED cannot pay it).")
            .arg(YellowbackFormat::zec(YellowbackJson::toInt(e, YellowbackRpc::EstimateSend::NETWORK_FEE_ZAT)));
    return tr("The YEC network fee is paid from your transparent YEC (YED cannot pay it); your node prices it by the transaction's size.");
}

QString YellowbackController::closeWarning(const QStringList& types) {
    if (types.isEmpty()) return QString();
    QStringList names;
    for (const QString& t : types) names << YellowbackFormat::typeLabel(t).toLower();
    return tr("A Yellowback %1 is waiting for its carrier to confirm (about one block). Your node builds the main transaction only while it runs, "
              "and it stops when YecWallet closes: closing now leaves the %1 unfinished until its window passes, and its carrier's YEC then comes back "
              "with \"Reclaim lapsed carriers\" on the Settings page.\n\nClose YecWallet anyway?").arg(names.join(", "));
}

void YellowbackController::validateAddress(const QString& addr, OkFn ok, ErrFn err) {
    call(YellowbackRpc::VALIDATEADDRESS, json::array({addr.toStdString()}), ok, err);
}

void YellowbackController::estimateCollateral(qint64 cents, int lockBlocks, OkFn ok, ErrFn err) {
    call(YellowbackRpc::ESTIMATECOLLATERAL, json::array({cents, lockBlocks}), ok, err);
}

// yed_mint <cents> <lockBlocks> [from] [bundleHex] [wait]: the bundle is always built from the
// pool ("" = the default) and wait is false, so the reply follows the carrier broadcast (W7).
void YellowbackController::mint(qint64 cents, int lockBlocks, const QString& from, qint64 maxCollateralZat, OkFn ok, ErrFn err) {
    // yed_mint cents lockBlocks ( "from" "bundleHex" wait maxCollateralZat )
    call(YellowbackRpc::MINT, json::array({cents, lockBlocks, from.toStdString(), "", false, maxCollateralZat}), ok, err);
}

void YellowbackController::send(const QString& addr, qint64 cents, OkFn ok, ErrFn err) {
    call(YellowbackRpc::SEND, json::array({addr.toStdString(), cents}), ok, err);
}

void YellowbackController::estimateRedeem(const QString& vaultTxid, OkFn ok, ErrFn err) {
    call(YellowbackRpc::ESTIMATEREDEEM, json::array({vaultTxid.toStdString()}), ok, err);
}

void YellowbackController::redeem(const QString& vaultTxid, const QString& to, OkFn ok, ErrFn err) {
    if (to.isEmpty()) call(YellowbackRpc::REDEEM, json::array({vaultTxid.toStdString()}), ok, err);
    else              call(YellowbackRpc::REDEEM, json::array({vaultTxid.toStdString(), to.toStdString()}), ok, err);
}

// yed_claim <vaultTxid> [to] [bundleHex] [wait]: "" for the default destination, the bundle
// from the pool, wait false (as yed_mint).
void YellowbackController::claim(const QString& vaultTxid, const QString& to, qint64 minOutZat, qint64 maxBurnCents, OkFn ok, ErrFn err) {
    // yed_claim "vaultTxid" ( "to" "bundleHex" wait minOutZat maxBurnCents )
    call(YellowbackRpc::CLAIM, json::array({vaultTxid.toStdString(), to.toStdString(), "", false, minOutZat, maxBurnCents}), ok, err);
}

void YellowbackController::claimNotice(const QString& vaultTxid, OkFn ok, ErrFn err) {
    call(YellowbackRpc::CLAIMNOTICE, json::array({vaultTxid.toStdString(), "", false}), ok, err);
}

void YellowbackController::sweepCarriers(OkFn ok, ErrFn err) {
    call(YellowbackRpc::SWEEPCARRIERS, json(nullptr), ok, err);
}

void YellowbackController::registerAttestor(const QString& bondYec, int lockBlocks, OkFn ok, ErrFn err) {
    call(YellowbackRpc::REGISTERATTESTOR, json::array({bondYec.toStdString(), lockBlocks}), ok, err);
}

void YellowbackController::withdrawBond(int seq, const QString& to, OkFn ok, ErrFn err) {
    if (to.isEmpty()) call(YellowbackRpc::WITHDRAWBOND, json::array({seq}), ok, err);
    else              call(YellowbackRpc::WITHDRAWBOND, json::array({seq, to.toStdString()}), ok, err);
}

void YellowbackController::heartbeat(const QString& memberKey, OkFn ok, ErrFn err) {
    const QString id = attestorSetId();
    if (id.isEmpty()) { if (err) err(tr("the node reports no YED attestor set")); return; }
    json params = json::array({id.toStdString()});
    if (!memberKey.isEmpty()) params.push_back(memberKey.toStdString());
    call(VaultRpc::SET_HEARTBEAT, params, ok, err);
}

// The member's own SET_REMOVE (the one removal of the attestor set that is valid): the record is
// WITHDRAWN from the next block and the bond returns bondMaturity blocks later.
void YellowbackController::leaveSet(const QString& memberKey, OkFn ok, ErrFn err) {
    const QString id = attestorSetId();
    if (id.isEmpty()) { if (err) err(tr("the node reports no YED attestor set")); return; }
    json params = json::array({id.toStdString()});
    if (!memberKey.isEmpty()) params.push_back(memberKey.toStdString());
    call(VaultRpc::SET_LEAVE, params, ok, err);
}

void YellowbackController::releaseIntent(const QString& outpoint, const QString& recipientScript, OkFn ok, ErrFn err) {
    json params = json::array({outpoint.toStdString()});
    if (!recipientScript.isEmpty()) params.push_back(recipientScript.toStdString());
    call(VaultRpc::VAULT_RELEASE, params, ok, err);
}

void YellowbackController::signCancelCosign(const QString& outpoint, qint64 priceMicroUsd, int seq, OkFn ok, ErrFn err) {
    json params = json::array({outpoint.toStdString()});
    if (priceMicroUsd >= 0 || seq >= 0) params.push_back(priceMicroUsd >= 0 ? json(priceMicroUsd) : json(nullptr));
    if (seq >= 0) params.push_back(seq);
    call(YellowbackRpc::SIGNCANCELCOSIGN, params, ok, err);
}

void YellowbackController::buildCancel(const QString& outpoint, const QStringList& cosigs, OkFn ok, ErrFn err) {
    json list = json::array();
    for (const QString& c : cosigs) list.push_back(c.toStdString());
    call(YellowbackRpc::BUILDCANCEL, json::array({outpoint.toStdString(), list}), ok, err);
}

QList<int> YellowbackController::walletCancelSeqs() const {
    QList<int> seqs;
    for (const auto& m : walletMembers()) {
        if (attestors == nullptr || m.status != VaultRpc::Member::STATUS_ACTIVE || !m.current || m.bondFrozen) continue;
        for (int i = 0; i < attestors->rowCount(QModelIndex()); i++) {
            const YellowbackAttestor* a = attestors->rowAt(i);
            if (a != nullptr && a->attestorPubKey.compare(m.key, Qt::CaseInsensitive) == 0 && !seqs.contains(a->seq)) seqs.append(a->seq);
        }
    }
    std::sort(seqs.begin(), seqs.end());
    return seqs;
}

void YellowbackController::signCancel(const QString& hex, OkFn ok, ErrFn err) {
    call(VaultRpc::SET_SIGNCANCEL, json::array({hex.toStdString()}), ok, err);
}

void YellowbackController::sendVaultTx(const QString& hex, OkFn ok, ErrFn err) {
    call(VaultRpc::VAULT_SEND, json::array({hex.toStdString()}), ok, err);
}

void YellowbackController::reportEquivocation(const QString& hexA, const QString& hexB, OkFn ok, ErrFn err) {
    call(YellowbackRpc::REPORTEQUIVOCATION, json::array({hexA.toStdString(), hexB.toStdString(), false}), ok, err);
}

// ── v3 two-step follow-up (W7) ────────────────────────────────────────────────────────────
// The rows of `type` present now are the baseline; the first row of that type not in it, and
// mined above the reference height (the main transaction spends a carrier that confirmed after
// R, so an older row is never it, even when the Transactions model was stale at the start), is
// the main transaction. The poll is a plain yed_listtransactions on a timer: the block that
// confirms the carrier is also the ChainTip on which the node builds the main transaction, so
// one or two polls after the main transaction is mined usually settle it. The timer is a child
// of this controller and dies with it.
//
// The match is by type and height, not by carrier: the node's yed_listtransactions rows carry
// no carrierTxid (ycash-dd src/rpc/yellowbackwallet.cpp yed_listtransactions), so two actions
// of one type pending at once (two mints, or one from another client of the same wallet) can
// be cross-attributed in the summary dialog. Plan A6 adds carrierTxid/mainTxid to the rows;
// this poll then matches on it (audit F-9).
//
// Two shapes the node's yed_listtransactions does not give as `type` (both node lines,
// ycash-dd and ycash6 src/rpc/yellowbackwallet.cpp yed_listtransactions):
//  - a claim of a vault this wallet owns is listed as "claimed" (the row closed an own vault),
//    so a claim accepts "claim" or "claimed";
//  - a CLAIM_NOTICE moves no YED and closes no vault, so it has no row at all (the contract's
//    "notice" type is not emitted). A notice is followed through yed_getnotice <vault> instead:
//    the record whose refHeight is the pending reply's is the one this action posted.
void YellowbackController::awaitPending(const QString& type, const QString& carrierTxid, int refHeight, OkFn done, ErrFn err,
                                        const QString& vaultTxid) {
    using namespace YellowbackRpc;
    auto known = std::make_shared<QSet<QString>>();
    auto accepts = [type](const QString& t) {
        return t == type || (type == Transaction::TYPE_CLAIM && t == Transaction::TYPE_CLAIMED);
    };
    for (int i = 0; i < transactions->rowCount(QModelIndex()); i++) {
        const YellowbackTx* t = transactions->txAt(i);
        if (t != nullptr && accepts(t->type)) known->insert(t->txid);
    }
    const bool byNotice = type == Transaction::TYPE_NOTICE && !vaultTxid.isEmpty();
    auto finished = std::make_shared<bool>(false);
    QTimer* timer = new QTimer(this);
    timer->setInterval(pendingPollMs);
    pendingTypes.append(type);   // W7: the main window asks before closing while this runs
    auto stop = [=, this]() {
        if (!*finished) pendingTypes.removeOne(type);
        *finished = true;
        timer->stop();
        timer->deleteLater();
    };
    auto finish = [=, this](const QString& txid) {
        stop();
        call(GETTXINFO, json::array({txid.toStdString()}),
            [=](const json& info) { if (done) done(info); },
            [=, this](const QString& e) {
                // The transaction exists; the summary just has fewer fields
                json fallback = {{TxInfo::TXID, txid.toStdString()}, {TxInfo::TYPE, type.toStdString()}};
                log("yed_gettxinfo after " + type + ": " + e);
                if (done) done(fallback);
            });
    };
    auto lapsed = [=, this]() {
        if (*finished || refWindow() <= 0 || indexHeight <= refHeight + refWindow()) return false;
        stop();
        if (err) err(tr("the carrier %1 lapsed: the chain passed reference height %2 plus the %3-block window and no %4 transaction appeared. "
                        "Its funds come back with \"Reclaim lapsed carriers\" on the Settings page.")
                         .arg(carrierTxid).arg(refHeight).arg(refWindow()).arg(type));
        return true;
    };
    auto failedPoll = [=, this](const QString& what, const QString& e, bool silent) {
        // The node is away: the transaction may still follow, so go on asking
        if (*finished || silent) return;
        stop();
        if (err) err(tr("%1 failed while waiting for the %2 transaction: %3").arg(what).arg(type).arg(e));
    };
    auto poll = [=, this]() {
        if (*finished) return;
        if (byNotice) {
            callOrFail(GETNOTICE, json::array({vaultTxid.toStdString()}),
                [=, this](const json& r) {
                    if (*finished) return;
                    const QString txid = YellowbackJson::toStr(r, NoticeRecord::TXID);
                    if (YellowbackJson::toBool(r, NoticeRecord::FOUND) && !txid.isEmpty() &&
                        YellowbackJson::toInt(r, NoticeRecord::REF_HEIGHT, -1) == refHeight) {
                        finish(txid);
                        return;
                    }
                    lapsed();
                },
                [=](const QString& e, bool silent) { failedPoll(GETNOTICE, e, silent); });
            return;
        }
        callOrFail(LISTTRANSACTIONS, json::array({50, 0}),
            [=, this](const json& arr) {
                if (*finished) return;
                if (arr.is_array()) {
                    for (auto& it : arr) {
                        YellowbackTx t = YellowbackTx::fromJson(it);
                        if (!accepts(t.type) || t.expired || known->contains(t.txid)) continue;
                        if (t.height > 0 && t.height <= refHeight) continue;
                        applyTransactions(arr);
                        finish(t.txid);
                        return;
                    }
                }
                lapsed();
            },
            [=](const QString& e, bool silent) { failedPoll(LISTTRANSACTIONS, e, silent); });
    };
    QObject::connect(timer, &QTimer::timeout, this, poll);
    timer->start();
}

void YellowbackController::getTxInfo(const QString& txid, OkFn ok, ErrFn err) {
    call(YellowbackRpc::GETTXINFO, json::array({txid.toStdString()}), ok, err);
}

void YellowbackController::getVault(const QString& txid, OkFn ok, ErrFn err) {
    call(YellowbackRpc::GETVAULT, json::array({txid.toStdString()}), ok, err);
}

void YellowbackController::getFeePayee(int refHeight, OkFn ok, ErrFn err) {
    // rpcversion 8: yed_getfeepayee <refHeight> [selectorHex]; the fee comes from the estimate RPCs
    call(YellowbackRpc::GETFEEPAYEE, json::array({refHeight}), ok, err);
}

void YellowbackController::estimateFee(qint64 mintedCents, OkFn ok, ErrFn err) {
    call(YellowbackRpc::ESTIMATEFEE, json::array({mintedCents}), ok, err);
}

YellowbackController::TermClass YellowbackController::classForLock(int lockBlocks) const {
    for (const auto& c : enabledClasses())
        if (lockBlocks >= c.minBlocks && lockBlocks <= c.maxBlocks) return c;
    return TermClass();
}

QList<YellowbackController::TermClass> YellowbackController::enabledClasses() const {
    QList<TermClass> out;
    for (const auto& c : termClasses()) if (c.enabled()) out.append(c);
    return out;
}

// ── Hardening H-1 / H-5 ───────────────────────────────────────────────────────────────────

bool YellowbackController::mintRequiresArmed() const {
    return YellowbackJson::toBool(infoJson, YellowbackRpc::Info::MINT_REQUIRES_ARMED, false);
}

bool YellowbackController::isArmed() const {
    return YellowbackJson::toBool(attest(), YellowbackRpc::Attest::ARMED, false);
}

QString YellowbackController::mintClassNote() const {
    QStringList lines;
    const auto all = termClasses();
    const auto on  = enabledClasses();
    if (!all.isEmpty() && on.size() < all.size()) {
        QStringList offered, disabled;
        for (const auto& c : all) {
            if (c.enabled())
                offered << tr("class %1 (lock %2–%3 blocks, about %4–%5 days, base ratio %6)").arg(c.name).arg(c.minBlocks).arg(c.maxBlocks)
                               .arg((qint64)c.minBlocks * YellowbackRpc::SECONDS_PER_BLOCK / 86400)
                               .arg((qint64)c.maxBlocks * YellowbackRpc::SECONDS_PER_BLOCK / 86400)
                               .arg(YellowbackFormat::bpsAsPercent(c.baseRatioBps));
            else
                disabled << c.name;
        }
        lines << (offered.isEmpty()
                  ? tr("No term class is enabled on this network: minting is not offered.")
                  : tr("Only %1 can be minted on this network: class %2 %3 disabled in this release's parameters.")
                        .arg(offered.join(tr(" or "))).arg(disabled.join(tr(" and "))).arg(disabled.size() == 1 ? tr("is") : tr("are")));
    }
    if (mintRequiresArmed())
        lines << (isArmed()
                  ? tr("Every mint on this network needs the attestation layer ARMED (it is): a mint priced without the attestors' bound would be VOID.")
                  : tr("Every mint on this network needs the attestation layer ARMED, and it is not (%1): minting waits for it, because a mint without an attested price would be VOID (mint-halted-unarmed).")
                        .arg(describeAttest(attest())));
    return lines.join(" ");
}

// ── Hardening H-9.3: local recomputation ──────────────────────────────────────────────────

static constexpr qint64 ZAT_PER_YEC = 100000000;

static const json& feesProtocol(const json& params) {
    using namespace YellowbackRpc;
    return YellowbackJson::obj(YellowbackJson::obj(params, Params::FEES), ParamsFees::PROTOCOL);
}

qint64 YellowbackController::protocolFeeUnitsFor(const json& params, qint64 debtCents) {
    using namespace YellowbackRpc;
    if (debtCents <= 0) return 0;
    const json& protocol = feesProtocol(params);
    qint64 units = 0, lo = 0;
    if (protocol.is_object() && protocol.find(ParamsFeesProtocol::BANDS) != protocol.end() && protocol[ParamsFeesProtocol::BANDS].is_array())
        for (const auto& band : protocol[ParamsFeesProtocol::BANDS]) {
            const bool unbounded = YellowbackJson::isNull(band, FeeBand::UPTO_CENTS) || !YellowbackJson::has(band, FeeBand::UPTO_CENTS);
            const qint64 hi = unbounded ? 0 : YellowbackJson::toInt(band, FeeBand::UPTO_CENTS);
            const qint64 inBand = (unbounded ? debtCents : std::min(debtCents, hi)) - lo;
            if (inBand <= 0) break;
            units += inBand * std::max<qint64>(0, YellowbackJson::toInt(band, FeeBand::BPS));
            if (unbounded) break;
            lo = hi;
        }
    return std::max(units, std::max<qint64>(0, YellowbackJson::toInt(protocol, ParamsFeesProtocol::FLOOR_CENTS)) * 10000);
}

qint64 YellowbackController::protocolFeeCentsFor(const json& params, qint64 debtCents) {
    return (protocolFeeUnitsFor(params, debtCents) + 9999) / 10000;
}

qint64 YellowbackController::protocolFeeZatFor(const json& params, qint64 debtCents, qint64 pMint) {
    if (pMint <= 0) return -1;
    const __int128 num = (__int128)protocolFeeUnitsFor(params, debtCents) * 100000000;
    return (qint64)((num + pMint - 1) / pMint);
}

qint64 YellowbackController::attestFeeZatFor(const json& params, qint64 feeZat) {
    using namespace YellowbackRpc;
    // rpcversion 8: params.fees.protocol.attestFeeBps; params.attest.attestFeeBps is the same value
    const json& protocol = feesProtocol(params);
    const qint64 bps = YellowbackJson::has(protocol, ParamsFeesProtocol::ATTEST_FEE_BPS)
        ? YellowbackJson::toInt(protocol, ParamsFeesProtocol::ATTEST_FEE_BPS)
        : YellowbackJson::toInt(YellowbackJson::obj(params, Params::ATTEST), ParamsAttest::ATTEST_FEE_BPS, 0);
    if (feeZat <= 0 || bps <= 0) return 0;
    return (qint64)((__int128)feeZat * bps / 10000);
}

qint64 YellowbackController::maxMintCentsIn(const json& params) {
    const qint64 v = YellowbackJson::toInt(params, YellowbackRpc::Params::MAX_MINT_CENTS, 0);
    return v > 0 ? v : YellowbackRpc::MAX_MINT_CENTS;
}

qint64 YellowbackController::maxVaultCentsIn(const json& params) {
    using namespace YellowbackRpc;
    const json& sc = YellowbackJson::obj(params, Params::SUPPLY_CAP);
    if (!YellowbackJson::has(sc, ParamsSupplyCap::MAX_VAULT_CENTS) || YellowbackJson::isNull(sc, ParamsSupplyCap::MAX_VAULT_CENTS)) return -1;
    return YellowbackJson::toInt(sc, ParamsSupplyCap::MAX_VAULT_CENTS, -1);
}

qint64 YellowbackController::networkFeeZatFor(const json& params, qint64 bytes, bool yellowback) {
    using namespace YellowbackRpc;
    const json& network = YellowbackJson::obj(YellowbackJson::obj(params, Params::FEES), ParamsFees::NETWORK);
    if (network.empty()) {   // a node without params.fees: the rpcversion-7 rule, -pqfeerate by size over the flat fee
        const qint64 floor = YellowbackJson::toInt(params, Params::FEE_ZAT, 1000);
        return std::max(floor, (pqFeeRateIn(params) * bytes + 999) / 1000);
    }
    const json& rate = YellowbackJson::obj(network, yellowback ? ParamsFeesNetwork::YELLOWBACK : ParamsFeesNetwork::PLAIN);
    const qint64 perKB = std::max(YellowbackJson::toInt(rate, NetworkRate::ZAT_PER_KB),
                                  YellowbackJson::toInt(network, ParamsFeesNetwork::FLOOR_ZAT_PER_KB));
    const qint64 flat = YellowbackJson::toInt(network, ParamsFeesNetwork::FLAT_ZAT, YellowbackJson::toInt(params, Params::FEE_ZAT, 1000));
    qint64 fee = std::max(flat, (qint64)((__int128)perKB * std::max<qint64>(0, bytes) / 1000));
    if (yellowback) {
        const qint64 cap = YellowbackJson::toInt(rate, NetworkRate::MAX_TX_FEE_ZAT, 0);
        if (cap > 0) fee = std::min(fee, std::max(cap, flat));
    }
    return fee;
}

QString YellowbackController::dollarsAndYec(qint64 cents, qint64 zat, qint64 pMint) {
    if (pMint <= 0 || zat < 0) return YellowbackFormat::cents(cents);
    return tr("%1 (%2 at the vault's mint price %3)").arg(YellowbackFormat::cents(cents)).arg(YellowbackFormat::zec(zat)).arg(YellowbackFormat::price(pMint));
}

qint64 YellowbackController::requiredZatFor(qint64 cents, qint64 minRatioBps, qint64 pMint) {
    if (cents <= 0 || minRatioBps <= 0 || pMint <= 0) return -1;
    const __int128 num = (__int128)cents * minRatioBps * ZAT_PER_YEC;
    __int128 r = (num + pMint - 1) / pMint;
    if (r % 1000 != 0) r += 1000 - r % 1000;
    if (r > (__int128)21000000 * ZAT_PER_YEC) return -1;    // MAX_MONEY (K14): mint-unsatisfiable
    return (qint64)r;
}

qint64 YellowbackController::mintCollateralZatFor(const json&, qint64 requiredZat) {
    // rpcversion 8 (MINT-5', D-Q-23): the 4 · FEE_MIN floor is gone, so the vault locks the requirement
    // (already rounded up to 1,000 zat): requiredZatFloored = requiredZat
    if (requiredZat < 0) return -1;
    qint64 c = requiredZat;
    if (c % 1000 != 0) c += 1000 - c % 1000;
    return c;
}

QStringList YellowbackController::checkEstimate(const json& params, int indexHeight, qint64 cents, int lockBlocks, const json& e) {
    using namespace YellowbackRpc;
    QStringList bad;
    auto mismatch = [&](const QString& what, qint64 node, qint64 local) {
        if (node != local) bad << tr("%1 is %2 where the parameters give %3").arg(what).arg(node).arg(local);
    };
    const int refLag = (int)YellowbackJson::toInt(params, Params::REF_LAG, 0);
    const int grace  = (int)YellowbackJson::toInt(params, Params::GRACE, 0);
    const int ref    = (int)YellowbackJson::toInt(e, Estimate::REF_HEIGHT, -1);
    const int refNow = std::max(0, indexHeight - refLag);
    // the node's tip may be one block past the wallet's last yed_getinfo: allow refNow + 1, never more
    if (ref != refNow && ref != refNow + 1)
        bad << tr("refHeight is %1 where the tip %2 less REF_LAG %3 gives %4").arg(ref).arg(indexHeight).arg(refLag).arg(refNow);
    const qint64 lock = YellowbackJson::toInt(e, Estimate::LOCK_HEIGHT, -1);
    mismatch(tr("lockHeight"), lock, (qint64)ref + lockBlocks);
    mismatch(tr("claimHeight"), YellowbackJson::toInt(e, Estimate::CLAIM_HEIGHT, -1), lock + grace);
    // the class and its ratio, from params.classes (enabled rows only, H-5)
    TermClass cls;
    if (params.is_object() && params.find(Params::CLASSES) != params.end() && params[Params::CLASSES].is_array())
        for (auto& c : params[Params::CLASSES]) {
            TermClass t;
            t.name = YellowbackJson::toStr(c, ParamClass::CLASS);
            t.minBlocks = (int)YellowbackJson::toInt(c, ParamClass::MIN_BLOCKS);
            t.maxBlocks = (int)YellowbackJson::toInt(c, ParamClass::MAX_BLOCKS);
            t.baseRatioBps = YellowbackJson::toInt(c, ParamClass::BASE_RATIO_BPS);
            if (t.enabled() && lockBlocks >= t.minBlocks && lockBlocks <= t.maxBlocks) { cls = t; break; }
        }
    if (cls.name.isEmpty()) {
        bad << tr("a lock of %1 blocks falls in no enabled term class").arg(lockBlocks);
        return bad;
    }
    if (YellowbackJson::toStr(e, Estimate::TERM_CLASS) != cls.name)
        bad << tr("termClass is %1 where a lock of %2 blocks is class %3").arg(YellowbackJson::toStr(e, Estimate::TERM_CLASS)).arg(lockBlocks).arg(cls.name);
    mismatch(tr("baseRatioBps"), YellowbackJson::toInt(e, Estimate::BASE_RATIO_BPS, -1), cls.baseRatioBps);
    const qint64 sigma = YellowbackJson::toInt(e, Estimate::SIGMA_MULT_BPS, -1);
    if (sigma < 10000) bad << tr("sigmaMultBps is %1, below its floor of 10000").arg(sigma);
    const qint64 minRatio = cls.baseRatioBps * sigma / 10000;
    mismatch(tr("minRatioBps"), YellowbackJson::toInt(e, Estimate::MIN_RATIO_BPS, -1), minRatio);
    if (!YellowbackJson::isNull(e, Estimate::REQUIRED_ZAT)) {
        const qint64 required = YellowbackJson::toInt(e, Estimate::REQUIRED_ZAT);
        const qint64 pMint = YellowbackJson::toInt(e, Estimate::P_MINT, -1);
        mismatch(tr("requiredZat"), required, requiredZatFor(cents, minRatio, pMint));
        // rpcversion 8: FEE-1' of the debt in dollars, and in YEC at the estimate's pMint (the price the vault stores)
        mismatch(tr("protocolFeeCents"), YellowbackJson::toInt(e, Estimate::PROTOCOL_FEE_CENTS, -1), protocolFeeCentsFor(params, cents));
        const qint64 feeZat = protocolFeeZatFor(params, cents, pMint);
        mismatch(tr("protocolFeeZat"), YellowbackJson::toInt(e, Estimate::PROTOCOL_FEE_ZAT, -1), feeZat);
        // AFEE-1' on the protocol fee, and only when a bundle was used (armed)
        if (YellowbackJson::has(e, Estimate::ATTEST_FEE_ZAT)) {
            const qint64 af = YellowbackJson::toInt(e, Estimate::ATTEST_FEE_ZAT);
            const bool bundle = !YellowbackJson::strings(e, Estimate::BUNDLE_SEQS).isEmpty() ||
                                (e.is_object() && e.find(Estimate::BUNDLE_SEQS) != e.end() && e[Estimate::BUNDLE_SEQS].is_array() && !e[Estimate::BUNDLE_SEQS].empty());
            mismatch(tr("attestFeeZat"), af, bundle ? attestFeeZatFor(params, feeZat) : 0);
        }
    }
    return bad;
}

QStringList YellowbackController::checkEstimateFee(const json& params, qint64 cents, const json& e) {
    using namespace YellowbackRpc;
    QStringList bad;
    const qint64 feeCents = YellowbackJson::toInt(e, EstimateFee::FEE_CENTS, -1);
    if (feeCents != protocolFeeCentsFor(params, cents))
        bad << tr("the protocol fee is %1 where the fee bands give %2 for a debt of %3")
                   .arg(YellowbackFormat::cents(feeCents)).arg(YellowbackFormat::cents(protocolFeeCentsFor(params, cents))).arg(YellowbackFormat::cents(cents));
    if (YellowbackJson::isNull(e, EstimateFee::P_MINT)) return bad;
    const qint64 fee = protocolFeeZatFor(params, cents, YellowbackJson::toInt(e, EstimateFee::P_MINT));
    if (YellowbackJson::toInt(e, EstimateFee::FEE_ZAT, -1) != fee)
        bad << tr("the protocol fee is %1 where %2 at the mint price gives %3")
                   .arg(YellowbackFormat::zec(YellowbackJson::toInt(e, EstimateFee::FEE_ZAT, -1))).arg(YellowbackFormat::cents(feeCents)).arg(YellowbackFormat::zec(fee));
    if (YellowbackJson::toInt(e, EstimateFee::ATTEST_FEE_ZAT, -1) != attestFeeZatFor(params, fee))
        bad << tr("the attestation fee is %1 where AFEE-1' gives %2")
                   .arg(YellowbackFormat::zec(YellowbackJson::toInt(e, EstimateFee::ATTEST_FEE_ZAT, -1))).arg(YellowbackFormat::zec(attestFeeZatFor(params, fee)));
    return bad;
}

QStringList YellowbackController::checkClaimable(const json& params, int indexHeight, const YellowbackClaimable& c) {
    QStringList bad;
    // rpcversion 8 (RED-3'): the claim pays FEE-1' of the debt at the vault's stored pMint
    const qint64 fee = protocolFeeZatFor(params, c.mintedCents, c.pMint);
    if (c.feeZat != fee)
        bad << tr("the protocol fee is %1 where %2 of the debt %3 at the vault's mint price %4 gives %5")
                   .arg(YellowbackFormat::zec(c.feeZat)).arg(YellowbackFormat::cents(protocolFeeCentsFor(params, c.mintedCents)))
                   .arg(YellowbackFormat::cents(c.mintedCents)).arg(c.pMint > 0 ? YellowbackFormat::price(c.pMint) : tr("(undefined)"))
                   .arg(fee < 0 ? tr("nothing") : YellowbackFormat::zec(fee));
    const qint64 af = attestFeeZatFor(params, fee);
    if (c.attestFeeZat != 0 && c.attestFeeZat != af)
        bad << tr("the attestation fee is %1 where AFEE-1' gives %2").arg(YellowbackFormat::zec(c.attestFeeZat)).arg(YellowbackFormat::zec(af));
    // rpcversion 5 (U-23, finding 33): the claimant intent carries the collateral less the RED-5
    // residual; the fees come from the claimant's own YEC, not from the collateral
    if (c.residualZat < 0 || c.collateralZat - c.residualZat <= 0)
        bad << tr("the residual %1 leaves nothing of the collateral %2 for the claimant").arg(YellowbackFormat::zec(c.residualZat)).arg(YellowbackFormat::zec(c.collateralZat));
    // rpcversion 6 (IT-2): under in-term claims the threshold decides at every height, not the claim height
    if (!YellowbackJson::toBool(params, YellowbackRpc::Params::IN_TERM_CLAIMS) && indexHeight < c.claimHeight)
        bad << tr("the claim height %1 is not reached (the chain is at %2)").arg(c.claimHeight).arg(indexHeight);
    return bad;
}

// ── rpcversion 6: in-term claims ──────────────────────────────────────────────────────────

bool YellowbackController::inTermClaims() const {
    return YellowbackJson::toBool(paramsJson, YellowbackRpc::Params::IN_TERM_CLAIMS);
}

qint64 YellowbackController::claimThresholdBps() const {
    return YellowbackJson::toInt(paramsJson, YellowbackRpc::Params::CLAIM_THRESHOLD_BPS, 11000);
}

qint64 YellowbackController::claimPriceNow() const {
    return YellowbackJson::isNull(statsJson, YellowbackRpc::Stats::P_CLAIM) ? 0 : YellowbackJson::toInt(statsJson, YellowbackRpc::Stats::P_CLAIM);
}

// ── rpcversion 7: post-quantum owners ─────────────────────────────────────────────────────

bool YellowbackController::falconActiveIn(const json& params) {
    return YellowbackJson::toBool(YellowbackJson::obj(params, YellowbackRpc::Params::PQ), YellowbackRpc::ParamsPq::FALCON_ACTIVE);
}

qint64 YellowbackController::pqFeeRateIn(const json& params) {
    return std::max<qint64>(0, YellowbackJson::toInt(YellowbackJson::obj(params, YellowbackRpc::Params::PQ), YellowbackRpc::ParamsPq::FEE_RATE_ZAT_PER_KB));
}

qint64 YellowbackController::pqOwnerSpendFeeZatFor(const json& params) {
    return networkFeeZatFor(params, PQ_OWNER_SPEND_BYTES, true);
}

QString YellowbackController::receiveAddressTypeFor(const json& params) {
    return falconActiveIn(params) ? YellowbackRpc::NewAddressType::PQ : YellowbackRpc::NewAddressType::P2PKH;
}

QString YellowbackController::yedRecipientRefusal(const json& v, bool falconActive) {
    using namespace YellowbackRpc::ValidateAddress;
    const QString type = YellowbackJson::toStr(v, TYPE);
    if (type == TYPE_PQ && YellowbackJson::toInt(v, PQSCHEME) == YellowbackRpc::PqScheme::SLH_DSA_SHA2_128S)
        return tr("That is a vault owner's post-quantum address (SLH-DSA), a vault identifier, not a YED receive address: "
                  "YED there would cost an 8 KB signature to move again. Ask the recipient for the address on their Receive page.");
    if (type == TYPE_P2PKH && falconActive)
        return tr("Since Falcon activation YED can only be held by post-quantum (Falcon) addresses, and this is an older address: "
                  "the network would refuse the transfer. Ask the recipient for a new address from their Receive page.");
    return QString();
}

QString YellowbackController::describePq(const json& params) {
    using namespace YellowbackRpc;
    const json& pq = YellowbackJson::obj(params, Params::PQ);
    if (pq.empty()) return QString();
    const bool falcon = YellowbackJson::toBool(pq, ParamsPq::FALCON_ACTIVE);
    const qint64 height = YellowbackJson::toInt(pq, ParamsPq::FALCON_HEIGHT, -1);
    QString line = tr("Post-quantum: every vault's owner key is SLH-DSA-SHA2-128s. ");
    if (falcon)
        line += tr("Falcon (FN-DSA-512) is active%1: YED is held only by post-quantum addresses.")
                    .arg(height >= 0 ? tr(" since height %1").arg(height) : QString());
    else if (height >= 0)
        line += tr("YED holders use ordinary addresses until Falcon (FN-DSA-512) activates at height %1.").arg(height);
    else
        line += tr("YED holders use ordinary (elliptic-curve) addresses; no Falcon activation height is set.");
    const json& network = YellowbackJson::obj(YellowbackJson::obj(params, Params::FEES), ParamsFees::NETWORK);
    const qint64 ybRate = YellowbackJson::toInt(YellowbackJson::obj(network, ParamsFeesNetwork::YELLOWBACK), NetworkRate::ZAT_PER_KB);
    const qint64 ybUsd  = YellowbackJson::toInt(YellowbackJson::obj(network, ParamsFeesNetwork::YELLOWBACK), NetworkRate::USD_PER_KB_MICRO);
    const qint64 rate = pqFeeRateIn(params);
    if (!network.empty() && ybRate > 0)
        line += " " % tr("Network fees are charged in dollars per KB at the attested price (%1 per KB for vault and YED transactions, %2 zat per KB now): "
                         "a redeem, which carries the ~8 KB owner signature, costs about %3.")
                          .arg(ybUsd > 0 ? QString("$%1").arg((double)ybUsd / 1e6, 0, 'f', 2) : tr("a fixed rate")).arg(ybRate)
                          .arg(YellowbackFormat::zec(pqOwnerSpendFeeZatFor(params)));
    else if (rate > 0)
        line += " " % tr("Network fees grow with size (%1 zat per KB): a redeem, which carries the ~8 KB owner signature, costs at least %2.")
                          .arg(rate).arg(YellowbackFormat::zec(pqOwnerSpendFeeZatFor(params)));
    return line;
}

QString YellowbackController::pqDisclosure() {
    return tr("Post-quantum: the vault's owner key is a post-quantum key (SLH-DSA-SHA2-128s) that your node creates and keeps in wallet.dat. "
              "Back up wallet.dat after this mint: the key exists only in that file. It protects the authority to redeem the vault. It does not make the rest of Ycash post-quantum: "
              "shielded (Sapling) YEC, the attestors' and pools' keys, and YED holder addresses before Falcon activation remain elliptic-curve. "
              "No hardware wallet, watch-only wallet or xpub supports post-quantum keys. Signing as the owner takes your node about 0.25-0.6 s, "
              "and the ~8 KB signature makes a redeem's network fee larger.");
}

qint64 YellowbackController::zatToCents(qint64 zat, qint64 priceMicroUsd) {
    if (priceMicroUsd <= 0) return -1;
    // zat / 10^8 YEC × µUSD / 10^6 × 100 cents = zat × µUSD / 10^12 (long double: zat × µUSD overflows int64)
    return (qint64)std::llround((long double)zat * (long double)priceMicroUsd / 1e12L);
}

QString YellowbackController::earlyFeeInDollars(qint64 earlyCents, qint64 earlyZat, qint64 bps, qint64 pMint, qint64 debtCents, int lockHeight) {
    QString line = tr("%1 of the %2 debt (%3)").arg(YellowbackFormat::cents(earlyCents)).arg(YellowbackFormat::cents(debtCents))
                       .arg(YellowbackFormat::bpsAsShortPercent(bps));
    if (pMint > 0 && earlyZat >= 0)
        line += tr(", %1 at the vault's mint price %2").arg(YellowbackFormat::zec(earlyZat)).arg(YellowbackFormat::price(pMint));
    return line % tr("; it disappears at the end of the term (height %1)").arg(lockHeight);
}

QString YellowbackController::redeemFeesText(const json& params, const YellowbackPosition& p, bool early) {
    QString out = tr("the protocol fee of %1").arg(dollarsAndYec(protocolFeeCentsFor(params, p.mintedCents),
                                                                 protocolFeeZatFor(params, p.mintedCents, p.pMint), p.pMint));
    if (early) {
        const qint64 bps = earlyRedeemFeeBpsFor(params, p.termClass);
        out += tr(" and the early-redeem fee of %1").arg(earlyFeeInDollars(earlyRedeemFeeCentsFor(params, p.termClass, p.mintedCents),
                                                                         earlyRedeemFeeZatFor(params, p.termClass, p.mintedCents, p.pMint),
                                                                         bps, p.pMint, p.mintedCents, p.lockHeight));
    }
    return out;
}

qint64 YellowbackController::earlyRedeemFeeBpsFor(const json& params, const QString& termClass) {
    using namespace YellowbackRpc;
    // the per-class row's value; the top-level array (A, B, C) when the row lacks it
    if (params.is_object() && params.find(Params::CLASSES) != params.end() && params[Params::CLASSES].is_array())
        for (auto& c : params[Params::CLASSES])
            if (YellowbackJson::toStr(c, ParamClass::CLASS) == termClass && YellowbackJson::has(c, ParamClass::EARLY_REDEEM_FEE_BPS))
                return YellowbackJson::toInt(c, ParamClass::EARLY_REDEEM_FEE_BPS);
    const int idx = termClass == "A" ? 0 : termClass == "B" ? 1 : termClass == "C" ? 2 : -1;
    if (idx >= 0 && params.is_object() && params.find(Params::EARLY_REDEEM_FEE_BPS) != params.end()) {
        const json& a = params[Params::EARLY_REDEEM_FEE_BPS];
        if (a.is_array() && (int)a.size() > idx && a[idx].is_number_integer()) return a[idx].get<qint64>();
    }
    return 0;
}

qint64 YellowbackController::earlyRedeemFeeZatFor(const json& params, const QString& termClass, qint64 debtCents, qint64 pMint) {
    const qint64 bps = earlyRedeemFeeBpsFor(params, termClass);
    if (debtCents <= 0 || bps <= 0 || pMint <= 0) return 0;
    const __int128 num = (__int128)debtCents * bps * 100000000;
    return (qint64)((num + pMint - 1) / pMint);
}

qint64 YellowbackController::earlyRedeemFeeCentsFor(const json& params, const QString& termClass, qint64 debtCents) {
    const qint64 bps = earlyRedeemFeeBpsFor(params, termClass);
    if (debtCents <= 0 || bps <= 0) return 0;
    return (debtCents * bps + 9999) / 10000;
}

QStringList YellowbackController::checkEstimateRedeem(const json& params, const YellowbackPosition& p, const json& e) {
    using namespace YellowbackRpc;
    QStringList bad;
    auto mismatch = [&](const QString& what, qint64 node, qint64 local) {
        if (node != local) bad << tr("%1 is %2 where the vault and the parameters give %3").arg(what).arg(node).arg(local);
    };
    if (YellowbackJson::toStr(e, EstimateRedeem::VAULT) != p.vaultName())
        bad << tr("the quote is for vault %1, not %2").arg(YellowbackJson::toStr(e, EstimateRedeem::VAULT)).arg(p.vaultName());
    if (p.status != Position::STATUS_ACTIVE) return bad;   // a VOID release burns and pays nothing
    mismatch(tr("burnedCents"), YellowbackJson::toInt(e, EstimateRedeem::BURNED_CENTS, -1), p.mintedCents);
    mismatch(tr("collateralZat"), YellowbackJson::toInt(e, EstimateRedeem::COLLATERAL_ZAT, -1), p.collateralZat);
    const qint64 height = YellowbackJson::toInt(e, EstimateRedeem::HEIGHT, -1);
    const bool early = height >= 0 && height < p.lockHeight;
    if (YellowbackJson::toBool(e, EstimateRedeem::EARLY) != early)
        bad << tr("early is %1 for height %2 and lock height %3").arg(YellowbackJson::toBool(e, EstimateRedeem::EARLY) ? "true" : "false").arg(height).arg(p.lockHeight);
    mismatch(tr("earlyRedeemFeeBps"), YellowbackJson::toInt(e, EstimateRedeem::EARLY_REDEEM_FEE_BPS, -1), earlyRedeemFeeBpsFor(params, p.termClass));
    // rpcversion 8: every fee is struck at the vault's stored pMint, which the quote repeats
    const qint64 pMint = YellowbackJson::toInt(e, EstimateRedeem::P_MINT, -1);
    if (p.pMint > 0) mismatch(tr("pMint"), pMint, p.pMint);
    const qint64 fee = YellowbackJson::toInt(e, EstimateRedeem::FEE_ZAT, -1);
    const qint64 earlyFee = YellowbackJson::toInt(e, EstimateRedeem::EARLY_REDEEM_FEE_ZAT, -1);
    if (fee == 0 && earlyFee == 0) return bad;              // FEE-0: no pool eligible, no fee output at all
    mismatch(tr("protocolFeeCents"), YellowbackJson::toInt(e, EstimateRedeem::PROTOCOL_FEE_CENTS, -1), protocolFeeCentsFor(params, p.mintedCents));
    const qint64 localFee = protocolFeeZatFor(params, p.mintedCents, pMint);
    mismatch(tr("protocolFeeZat"), YellowbackJson::toInt(e, EstimateRedeem::PROTOCOL_FEE_ZAT, -1), localFee);
    const qint64 localEarly = early ? earlyRedeemFeeZatFor(params, p.termClass, p.mintedCents, pMint) : 0;
    mismatch(tr("earlyRedeemFeeZat"), earlyFee, localEarly);
    mismatch(tr("earlyRedeemFeeCents"), YellowbackJson::toInt(e, EstimateRedeem::EARLY_REDEEM_FEE_CENTS, -1),
             early ? earlyRedeemFeeCentsFor(params, p.termClass, p.mintedCents) : 0);
    mismatch(tr("feeZat"), fee, localFee + localEarly);
    return bad;
}

QString YellowbackController::thresholdWarning(const YellowbackPosition& p, qint64 pClaimMicroUsd) {
    using namespace YellowbackRpc::Position;
    if (p.status != STATUS_ACTIVE) return QString();
    const QString vault = p.txid.left(12) % "…";
    if (p.claimable)
        return tr("Vault %1 is claimable now: its collateral is below the claim threshold at the claim price, so anyone may close it by paying its debt, "
                  "and you would then usually receive nothing back. Redeem it now to stop that.").arg(vault);
    if (YellowbackPositionsModel::nearThreshold(p, pClaimMicroUsd))
        return tr("Vault %1 becomes claimable if the claim price falls below %2 (it is %3 now): redeem it, or be ready to, before that happens.")
            .arg(vault).arg(YellowbackFormat::price(p.underwaterAt)).arg(YellowbackFormat::price(pClaimMicroUsd));
    return QString();
}

QStringList YellowbackController::checkVaultHeights(const json& params, const YellowbackPosition& p) {
    QStringList bad;
    if (!params.is_object() || !YellowbackJson::has(params, YellowbackRpc::Params::GRACE)) return bad;
    const int grace = (int)YellowbackJson::toInt(params, YellowbackRpc::Params::GRACE);
    if (p.claimHeight != p.lockHeight + grace)
        bad << tr("its claim height %1 is not its lock height %2 plus GRACE %3").arg(p.claimHeight).arg(p.lockHeight).arg(grace);
    if (p.lockHeight <= p.refHeight)
        bad << tr("its lock height %1 is not after its reference height %2").arg(p.lockHeight).arg(p.refHeight);
    return bad;
}

// ── Hardening H-9.2: deadlines ────────────────────────────────────────────────────────────

QString YellowbackController::deadlineWarning(const YellowbackPosition& p, int height) {
    using namespace YellowbackRpc::Position;
    if (height > 0 && p.status == STATUS_CLAIMING) {
        // rpcversion 5: an own vault under a claim intent; it is the attestors' to stop, not the owner's
        const YellowbackIntent* c = p.claimantIntent();
        if (c != nullptr && height + 1 < c->releaseHeight)
            return tr("Vault %1 is being claimed (claim at height %2): its collateral goes to the claimant at height %3 unless a member of the attestor set cancels the claim as made at a wrong price.")
                .arg(p.txid.left(12) % "…").arg(c->height).arg(c->releaseHeight);
        return QString();
    }
    if (height <= 0 || (p.status != STATUS_ACTIVE && p.status != STATUS_VOID)) return QString();
    if (height < p.claimHeight - BLOCKS_PER_DAY) return QString();
    const QString vault = p.txid.left(12) % "…";
    const QString when = YellowbackFormat::localDateTime(YellowbackFormat::estimateDate(p.claimHeight, height));
    if (p.status == STATUS_VOID) {
        if (height >= p.claimHeight)
            return tr("VOID vault %1 is past its claim height %2: anyone may take its collateral by the claim path. Release it now.").arg(vault).arg(p.claimHeight);
        return tr("VOID vault %1 reaches its claim height %2 (~%3, in %4): release its collateral before then.")
            .arg(vault).arg(p.claimHeight).arg(when).arg(YellowbackFormat::blocksAndDuration(p.claimHeight - height));
    }
    if (height >= p.claimHeight)
        return tr("Vault %1 is past its claim height %2: anyone may claim its collateral by burning its debt once it is underwater. Redeem or renew it now.")
            .arg(vault).arg(p.claimHeight);
    return tr("Vault %1 reaches its claim height %2 (~%3, in %4): redeem or renew it before then. After it, anyone may claim the collateral by burning its debt once it is underwater.")
        .arg(vault).arg(p.claimHeight).arg(when).arg(YellowbackFormat::blocksAndDuration(p.claimHeight - height));
}

QStringList YellowbackController::deadlineWarnings() const {
    QStringList out;
    for (int i = 0; ; i++) {
        const YellowbackPosition* p = positions->positionAt(i);
        if (p == nullptr) break;
        // rpcversion 6: under in-term claims an ACTIVE vault's danger is the threshold, not the claim height
        QString w = inTermClaims() && p->status == YellowbackRpc::Position::STATUS_ACTIVE
            ? thresholdWarning(*p, claimPriceNow()) : deadlineWarning(*p, indexHeight);
        if (!w.isEmpty()) out << w;
    }
    return out;
}

int YellowbackController::renewLockBlocks(const YellowbackPosition& p) const {
    const int own = p.lockHeight - p.refHeight;
    if (own > 0 && !classForLock(own).name.isEmpty()) return own;
    const auto on = enabledClasses();
    return on.isEmpty() ? 0 : on.first().minBlocks;
}

// ── Error identifiers (§4.5) ──────────────────────────────────────────────────────────────

QString YellowbackController::explainErrorFor(const QString& e, const QString& action) {
    using namespace YellowbackRpc;
    auto is = [&](const char* id) { return e.startsWith(id, Qt::CaseInsensitive); };
    if (is(Errors::INSUFFICIENT_YEC)) {
        if (action == SEND)
            return tr("A YED transfer pays its network fee in YEC, never in YED, and this wallet has too little confirmed, unlocked transparent YEC for it. "
                      "Move some YEC to a transparent address of this wallet (and wait for a confirmation), then send again.");
        if (action == REDEEM)
            return tr("A redemption pays its protocol and network fees from the vault's own collateral, so the node needed YEC it could not find among this "
                      "wallet's confirmed, unlocked coins (collateral an earlier redemption returned counts only once that is mined). Wait for a confirmation and try again.");
        if (action == CLAIM)
            return tr("A claim pays its network fee and its carrier from this wallet's confirmed, unlocked YEC (the YED it burns pays the debt, not the fee). "
                      "Move some YEC to a transparent address of this wallet first.");
        if (action == MINT || action.isEmpty())
            return tr("The wallet cannot cover the collateral, the carrier and the fees from confirmed, unlocked YEC.");
        return tr("This transaction's network fee is paid from YEC, and the wallet has too little confirmed, unlocked YEC for it.");
    }
    return explainError(e);
}

QString YellowbackController::explainError(const QString& e) {
    using namespace YellowbackRpc;
    auto is = [&](const char* id) { return e.startsWith(id, Qt::CaseInsensitive); };
    if (isMethodNotFound(e))
        return tr("The connected node does not offer this command. It needs a ycashd release with the vault upgrade and this Yellowback RPC, on a network whose YED attestor set is configured.");
    if (is(Errors::INDEX_UNHEALTHY))
        return tr("The node's Yellowback index is unhealthy; restart ycashd with -reindex-yellowback.");
    if (is(Errors::CHANGE_FLOOR))
        return tr("The YED change left over would be below the minimum output; the node's message names the amounts that work.");
    if (is(Errors::NOT_YELLOWBACK_ADDRESS))
        return tr("The recipient is not a Yellowback address of this network.");
    if (is(Errors::INSUFFICIENT_YED))
        return tr("Your confirmed YED is below what this transaction needs to burn or send.");
    if (is(Errors::VAULT_LOCKED))
        return tr("The vault's lock height has not been reached; the collateral cannot leave it before then (a rule every Ycash node enforces).");
    if (is(Errors::VAULT_NOT_ACTIVE))
        return tr("The vault is already closed or claimed; there is nothing left to release.");
    if (is(Errors::VAULT_NOT_OWNED))
        return tr("This wallet does not hold the owner key of that vault.");
    if (is(Errors::VAULT_NOT_FOUND))
        return tr("The node's index knows no vault by that txid.");
    if (is(Errors::CLAIM_NOT_YET))
        return tr("The vault's claim height has not been reached.");
    if (is(Errors::CLAIM_NOT_UNDERWATER))
        return tr("At the claim price the vault is not underwater, so the claim would be an invalid transaction under the Yellowback consensus rules.");
    if (is(Errors::MINTPOL_NOT_ACTIVE))
        return tr("The vault upgrade is not active at the reference height: minting waits for it.");
    if (is(Errors::MINTPOL_NO_PRICE))
        return tr("No mint price is defined at the reference height: too few recent blocks carry a price quote.");
    if (is(Errors::MINTPOL_GLOBAL_RATIO))
        return tr("Minting is paused: the network's overall collateral ratio is too low.");
    if (is(Errors::MINTPOL_DIVERGENCE))
        return tr("Minting is paused: the fast and slow price medians diverge too much.");
    if (is(Errors::MINTPOL_CAP)) {
        // W20: a node with the soft cap names the classes that can still mint above it
        if (e.contains("above the cap only"))
            return tr("This mint would take YED in circulation above the supply cap, and its class does not reach the floor a mint above the cap needs. "
                      "Choose the lock length of a class the node names, or a smaller amount.");
        return tr("Minting is paused: the supply cap is reached.");
    }
    // rpcversion 8: the module's mint verdicts arrive bare or after mempool-check-failed:, so match them anywhere
    if (e.contains(RpcErrors::MINT_VAULT_SHARE, Qt::CaseInsensitive))
        return tr("One mint may create at most a tenth of the supply cap (and always at least $10,000) of YED: mint a smaller amount, or split it over several vaults.");
    if (e.contains(RpcErrors::MINT_SUPPLY_CAP, Qt::CaseInsensitive))
        return tr("This mint would take YED in circulation above the supply cap (15 % of the value of the circulating YEC), and its class does not reach the floor a mint above the cap needs. "
                  "Choose a longer lock class, a smaller amount, or wait for redemptions or a higher YEC price.");
    if (e.contains(RpcErrors::BAD_MINT_FEE, Qt::CaseInsensitive))
        return tr("The mint's protocol fee output is below the fee its debt owes at the mint price; the node would refuse it. Re-estimate and try again.");
    if (is(Errors::BAD_MINT_AMOUNT))
        return tr("A mint must lie between the minimum and the maximum mint ($100,000); the node's message names the bounds.");
    if (is(Errors::MINT_UNSATISFIABLE))
        return tr("The collateral this mint needs exceeds the maximum amount of YEC.");
    if (is(Errors::MINTPOL_UNARMED))
        return tr("Minting is paused: this network requires the attestation layer to be ARMED for every mint, and it is not at the reference height. Nothing was sent.");
    if (is(Errors::MINT_BAD_LOCK)) {
        // The node names the enabled ranges and any disabled class in a trailing parenthesis; echo it rather
        // than hard-coding which classes a network enables (all three on mainnet and testnet, D-IT-9).
        const int open = e.indexOf('('), close = e.lastIndexOf(')');
        if (open >= 0 && close > open)
            return tr("The lock length falls in no enabled term class. The node reports: %1.").arg(e.mid(open + 1, close - open - 1));
        return tr("The lock length falls in no enabled term class.");
    }
    if (is(Errors::CLAIM_BURN_ABOVE_MAX))
        return tr("The claim would burn more YED than the vault's debt you confirmed, so nothing was sent. Re-check the claimable list and confirm again.");
    if (is(Errors::COLLATERAL_ABOVE_MAX))
        return tr("The price moved: at the node's reference height the mint would lock more YEC than the amount you confirmed, so nothing was sent. Re-estimate and confirm again.");
    if (is(Errors::CLAIM_OUT_BELOW_MIN))
        return tr("The price moved: at the node's reference height the claim would pay out less YEC than the amount you confirmed, so nothing was sent. Re-check the claimable list and confirm again.");
    if (is(Errors::MEMPOOL_CHECK_FAILED))
        return tr("The node's own check of the Yellowback consensus rules refused the transaction (it would be invalid), so nothing was signed or sent.");
    if (is(Errors::BAD_ADDRESS))
        return tr("A claim pays a claim intent, whose recipient must be a transparent address; claim to a transparent address and shield the YEC afterwards.");
    if (is(RpcErrors::REGISTER_NEEDS_ADMISSION))
        return tr("The attestor set is not open: the join was signed by the new member key only and needs admission signatures from current members. "
                  "The node's message carries the partly signed transaction for set_signact and set_sendact.");
    if (is(RpcErrors::NO_ATTESTOR_SET))
        return tr("This network has no YED attestor set configured.");
    // v3
    if (is(Errors::BUNDLE_INSUFFICIENT))
        return tr("Too few of the selected attestors have a fresh attestation in this node's pool. The subscriber fills the pool (Settings); nothing was sent.");
    if (is(Errors::MINT10_DIVERGED))
        return tr("The pools' and the attestors' prices disagree by more than the allowed margin, so minting is paused; nothing was sent.");
    if (is(Errors::BUNDLE_MALFORMED))
        return tr("The bundle given to the node is not a bundle.");
    if (is(Errors::INSUFFICIENT_YEC))
        return tr("The wallet cannot cover the collateral, the carrier and the fees from confirmed, unlocked YEC.");
    if (is(Errors::VAULT_SPEND_PENDING))
        return tr("A transaction spending this vault (a redemption or a claim) is already waiting in the mempool. Wait for it to be mined, or to expire, "
                  "before trying again: a second one would conflict with it.");
    if (is(Errors::TOO_MANY_COINS))
        return tr("Paying for this would take so many small YEC coins that the transaction would be too large to relay (pool payouts often leave many). "
                  "Combine them first by sending YEC to yourself, wait for a confirmation, then try again.");
    if (is(Errors::NOTICE_STANDING))
        return tr("A claim notice already stands against this vault; a second one cannot reset its clock.");
    if (is(Errors::NOTICE_NOT_UNDERWATER))
        return tr("Under this node's attested prices the vault is not below the emergency ratio (or the layer is not armed), so a notice would be meaningless.");
    if (is(Errors::BOND_BELOW_MIN))
        return tr("The bond is below the minimum an attestor must post.");
    if (is(Errors::LOCK_BELOW_MIN))
        return tr("The bond lock is shorter than the minimum (or its locktime is too far out).");
    if (is(Errors::BOND_LOCKED))
        return tr("The bond's locktime has not passed; the bond cannot be withdrawn before it (every Ycash node enforces that lock).");
    if (is(Errors::BOND_SPENT))
        return tr("The bond has already been withdrawn.");
    if (is(Errors::NOT_EQUIVOCATION))
        return tr("The two attestations are not an equivocation: they must be the same attestor, the same cited height, different prices, both validly signed over this chain's block hash.");
    if (is(Errors::ATTEST_KEY_NOT_HELD))
        return tr("This wallet does not hold the key this attestor action needs (the member key: since P4-b it is the hot key and the bond key at once).");
    if (is(Errors::ATTEST_UNKNOWN_SEQ))
        return tr("The node knows no attestor with that sequence number (a join counts once its transaction confirms).");
    if (is(Errors::ATTEST_MALFORMED))
        return tr("An attestation is 74 bytes (148 characters of hex).");
    if (is(Errors::ATTEST_RANGE))
        return tr("The price is outside the range an attestation may carry.");
    if (is(Errors::EQUIVOCATION_GUARD))
        return tr("This node already signed a different price for that height; signing another would be an equivocation, so it refused.");
    if (e.contains(RpcErrors::WALLET_LOCKED))
        return tr("Unlock the wallet first (walletpassphrase in the console tab).");
    return QString();
}

bool YellowbackController::parseBundleInsufficient(const QString& e, int* count, int* selected, QList<int>* missing) {
    if (!e.startsWith(YellowbackRpc::Errors::BUNDLE_INSUFFICIENT, Qt::CaseInsensitive)) return false;
    static const QRegularExpression re("(\\d+) of (\\d+) selected attestors");
    auto m = re.match(e);
    if (count)    *count    = m.hasMatch() ? m.captured(1).toInt() : 0;
    if (selected) *selected = m.hasMatch() ? m.captured(2).toInt() : 0;
    if (missing) {
        missing->clear();
        static const QRegularExpression seqs("missing seq ([0-9, ]+)");
        auto ms = seqs.match(e);
        if (ms.hasMatch())
            for (const QString& n : ms.captured(1).split(',', Qt::SkipEmptyParts))
                if (!n.trimmed().isEmpty()) missing->append(n.trimmed().toInt());
    }
    return true;
}

bool YellowbackController::parseChangeFloor(const QString& e, qint64* allCents, qint64* atMost) {
    // "change-floor: ... send 12345 cents (all selected inputs) or at most 12245 cents"; the
    // prototype's C20 wording carried the same two figures in the same order.
    static const QRegularExpression re("send (\\d+) cents.*?or at most (\\d+) cents");
    auto m = re.match(e);
    if (!m.hasMatch()) return false;
    if (allCents) *allCents = m.captured(1).toLongLong();
    if (atMost)   *atMost   = m.captured(2).toLongLong();
    return true;
}
