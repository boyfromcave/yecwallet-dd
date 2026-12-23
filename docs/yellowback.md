# Yellowback in YecWallet — development notes

YecWallet's Yellowback tab drives Ycash Yellowback (YED) on a node built from `upgrade/vault`: the
Ycash vault upgrade (`UPGRADE_VAULT`, branch ID `6d5b7a31`), with YED as the rule module of the
upgrade's vault primitive. The wallet accepts `rpcversion` 9 (beta2), 10 (beta3) and 11 (beta4)
(`Settings::getYellowbackMinRpcVersion` to `getYellowbackRpcVersion`); a node at any other version
disables the tab, which names the accepted range and the node's number. The sections on rpcversion
7 and 8 below are the history of those steps. Yellowback's rules are
consensus wherever the upgrade and the network's YED attestor set are configured, so the wallet
shows the upgrade's status (`yed_getinfo.upgrade`, `vault_getinfo`) and writes no `ycash.conf`
key for Yellowback. A `-32601` ("Method not found") from `yed_getinfo` means the node has no vault
upgrade or no YED attestor set; the tab then says so and names the regtest flags
(`-nuparams=6d5b7a31:<height> -yellowbackattestorset=<setid>`).

The node-side contract lives in `ycash-dd/doc/yellowback-rpc.md` and `doc/vault-rpc.md`. Every
`yed_*` method and result field this wallet depends on is listed once in `src/yellowbackrpc.h`,
every `set_*` / `vault_*` method in `src/vaultrpc.h`. The generated RPC contract the wallet is
checked against is `docs/yellowback-rpc-contract.json` (written by the workspace's `make spec`,
never edited here); `tests/check-rpc-contract.py` asserts that every field `src/yellowbackrpc.h`
reads is in it (`// optional` marks fields the contract's example omits).

## What appears when

The wallet shows a feature only where the connected node's network has its upgrade. It reads this from
`getblockchaininfo` at every refresh (`src/featuregate.h`), so a node that is started again with a new
height is followed without a restart of the wallet.

| The vault upgrade is | Yellowback tab, "Yellowback (YED)" and "YEC in vaults" rows |
|---|---|
| not set on this network | hidden, and the wallet sends no `yed_*`, `vault_*` or `set_*` call |
| scheduled at a height | shown, with the height, the blocks left and an estimated date; every action is off |
| active in the next block | shown in full, as far as the node's Yellowback is ready |

- **Funds are never hidden, and an amount that is not known is never shown as 0.** What the wallet holds is
  recorded with the height, per network and per wallet (the seed's fingerprint from `getwalletinfo`), once
  the node has named its wallet and its chain is complete at that height. Where the node cannot answer, the
  rows and the pages say "last seen ... at height ...", or "unknown". That is so on a node without the
  upgrade, on one without Yellowback, and on one that builds its chain again and has not come to that height.
  The same holds while a wallet is restored from its phrase (`getwalletinfo.restore_in_progress`).
- **The chain is complete** when the node has every block it knows a header of (`blocks` >= `headers`) and a
  verification progress of 99.99% or more. More than two blocks behind the newest header, or a node that gives
  no `headers`, counts as still syncing.
- **Yugen** follows the same rules on the Balance tab: hidden while not set, "(from height N)" while
  scheduled, in full once active, and always shown when something is held, on its way or on record. Total says
  "(without Yugen)" where the Yugen amount is unknown or an earlier one.
- **A Yugen balance of 0** counts only for a wallet with a Yugen address in `z_listaddresses`. ycashd and yewd make
  the Yugen account with the first address (`z_getnewaddress yugen`) and before that answer 0 without an error, also
  for a wallet restored from its phrase that has money there. Then the last recorded amount is shown, or
  "(no address yet)" where there is no record. The wallet has no button that makes the address.
- **A Yugen amount below the record** can be the unfinished answer of a node that is still scanning, which the node does
  not say. The record stays and both are shown ("the node reports 0 YEC; last seen 5 YEC at height 220") until the
  node lists Yugen sends above the record's height that explain the whole difference, or has given the same amount at
  100 different heights (about two hours) while complete and unlocked. A send without change, one that empties the
  account for example, comes from the node without a height and explains nothing: then the 100 heights apply.
- **A locked wallet**: the node answers with the Yugen account of the last unlock. The amount says so and is not
  recorded.
- **The blocks left** are counted from the network's height. While the node is syncing that is its own
  estimate (`estimatedheight`); without one the text says that the node is syncing and gives no date.
- **A node that did not answer `yed_getinfo`** is asked again when the upgrade's state changes, and with a new
  block at most once a minute.
- **Addresses.** The Send tab refuses a Yugen, YED or post-quantum address that this network cannot pay
  yet, or that belongs to another network, and says why. The address book takes an address of a scheduled
  upgrade, but not one of an upgrade that is not set.
- **Settings, "Show upcoming features"** (off by default) shows the pages also where the upgrade has no
  height. They are read-only and say so.

## The flow, screen by screen

The wallet never talks to anything but the local node, and never holds key material: every
transaction is built, checked against the Yellowback consensus rules, signed and committed by
`ycashd`. The wallet validates what it can locally, shows one confirmation with the figures the
node reported, makes the call, and shows the node's result. Mints and claims are two-step: the
node first sends a carrier, and the wallet's follow-up posts the mint or claim once the carrier is
mined.

| Action | Before the confirmation | The call | After |
|---|---|---|---|
| **Mint** (Mint page) | amount in `[MIN_MINT, MAX_MINT]`, the mint gate from `yed_getstats` (`haltMask` names, `mintingAllowed`, `mintableClasses`, cap headroom) and `yed_getinfo.mintRequiresArmed`, class derived from the lock length (`params.classes`), a fresh `yed_estimatecollateral <cents> <lockBlocks>` (`requiredZat`, `termClass`, `lockHeight`, `claimHeight`, `minRatioBps`, `baseRatioBps`, `sigmaMultBps`, `pMint`, `refHeight`, rpcversion 8: `protocolFeeCents`, `protocolFeeZat`), the payee from `yed_getfeepayee <refHeight>` (`default.payoutAddress`, `preferred`; `fee-no-eligible-payee` is shown as "none"); the page's fee line from `yed_estimatefee <cents>` | `yed_mint <cents> <lockBlocks> [from] "" false <maxCollateralZat>` (`from` = a `ys1…` funding address) | `txid`, `vault`, `termClass`, `lockHeight`, `claimHeight`, `collateralZat`, `feeZat`, `payee`, `fundedFrom`, `warning`; the wallet.dat backup nag is raised |
| **Send** (Send page) | prefix check (`ye`/`yt`/`yr` from `yed_getinfo.network`), `s1…`/`ys…`/`z…` refused locally, amount ≥ `MIN_OUTPUT`, spendable balance (`yed_getbalance.spendableCents`, else `confirmedCents`), `yed_validateaddress` (`isvalid`, `reason`), then the dry run `yed_estimatesend {address: cents}`: an unworkable reply (`change-floor`, `insufficient-yed`) stops before the confirmation with its `alternatives`; a workable one puts the coins, the change and the YEC fee (`networkFeeZat`, when the node reports it) in the confirmation. A node without the dry run falls back to the whole-balance change check | `yed_send <address> <cents>` | `txid`, `changeCents`, `expiryHeight`; a `change-floor` refusal's two workable amounts ("send N cents … or at most M cents") are parsed into the hint |
| **Redeem** (Vaults row, Redeem page) | ACTIVE at or past `lockHeight`, `mintedCents` ≤ confirmed YED, the fees and payee from `yed_estimateredeem <vaultTxid>` (rpcversion 8: on every node; `pMint`, `protocolFeeCents`, `protocolFeeZat`, `earlyRedeemFeeCents`, `earlyRedeemFeeZat`), destination (Redeem page: a fresh own address, or one of the wallet's `s1…`/`ys1…` addresses) | `yed_redeem <vaultTxid> [to]` | `txid`, `burnedCents`, `feeZat`, `payee`, `collateralOut`, `to` |
| **Renew** (Vaults row) | from `lockHeight`, one confirmation for both legs | `yed_redeem`, then, once `yed_listpositions` reads the vault CLOSED, `yed_mint` of the same debt with the vault's lock length (or the shortest enabled one), held to the confirmed `maxCollateralZat` | a notice per leg; a mint that cannot be built (minting paused, price past the cap, the vault claimed instead) stops the renewal and sends nothing else |
| **Claim** (Claim page) | a `yed_listclaimable` row (`vault`, `ownerAddress`, `collateralZat`, `mintedCents`, `feeZat`, `claimHeight`, `underwaterAt`, `pClaim`); `mintedCents` ≤ confirmed YED; a transparent destination | `yed_claim <vaultTxid> [to] "" false <minOutZat> <maxBurnCents>` | the debt is burned and the collateral, less the owner's residual, moves into a claimant intent that waits `CLAIM_DELAY`; the vault is CLAIMING |
| **Notice** (Vaults row) | a vault below the emergency ratio under the attested prices; anyone may post one (it costs the carrier and a network fee, no YED) | `yed_claimnotice <vaultTxid>` | the carrier, then the notice |
| **Release** (Pending claims) | an intent of a CLAIMING vault (`yed_listvaults CLAIMING`, merged into the vault rows) at or past its release height | `vault_release` (the claimant's intent with no recipient argument; the owner's residual with the owner's PQPKH script `20 <ownerHash> 51\|52 c2`, rpcversion 7) | `txid`; the vault becomes CLAIMED |
| **Cancel wrong-price claim** (Pending claims; only when this wallet holds a current member key of the YED attestor set) | a warning naming the burn that is re-issued (the CLAIMING vault's `burnedCents`, CAN-1), the claimant's lost YEC costs (the claim's `feeZat` from `yed_gettxinfo`, and network fees), the co-signatures needed (`cancelsRequired`, CAN-2) and the equivocation risk; then one `yed_signcancelcosign` per seat of this wallet (a seat whose guard holds no price for the claim's `refHeight` is asked for one, `price-required`); when that gives fewer than `cancelsRequired`, a prompt for the other members' co-signatures (138 hex each), and nothing is signed with the set key without them | `yed_signcancelcosign <intent> [price] [seq]`, `yed_buildcancel <intent> <cosigs>`, `set_signcancel`, `vault_send` (never the primitive's `vault_buildcancel`, which refuses a YED intent) | the vault is ACTIVE again under the cancel's txid and the burn is a YED token at its output 1 (`refund`); the signed cancel is kept (`yellowback/signedcancel/<outpoint>`) and only ever re-sent, because two different signed spends of one intent are a provable equivocation |
| **Register / Heartbeat / Leave / Withdraw bond / Report** (Attestors page) | this wallet's member keys of the YED attestor set (`set_getinfo`: current or dormant, last act, bond frozen); the bond minimum `params.attest.bondMinZat` (D-Q-30: computed from YED vault collateral, between `bondMinFloorZat` and `bondMinCapZat`), shown in the banner and the register prompt, whose default adds 10 % headroom (at most the cap); a bond below it is refused before the call, one within 10 % of it (below the cap) gets the headroom advice; no lock prompt while `bondMinLock` is 0. Leave is offered on a member row whose `attestorPubKey` is an active member key of this wallet; Withdraw is offered only on a `WITHDRAWN` (left or `evicted`), unfrozen, unspent row from `statusHeight + bondMaturity` (and the script's `bondLocktime`), the unlock height shown otherwise | `yed_registerattestor <bond> <lockBlocks>` (a `SET_JOIN`), `set_heartbeat`, `set_leave <attestorSetId> <attestorPubKey>` (the member's own `SET_REMOVE`; the bond exit delay), `yed_withdrawbond`, `yed_reportequivocation` | `txid`; register: `warning` (`bond-near-min: …` explained with the headroom advice); `set_leave`: `exitheight`, `bondspendableat` |
| **Release** (Vaults row, VOID) | a VOID vault (recorded before the vault upgrade; it created no YED), at or past `lockHeight` | `yed_redeem <vaultTxid>` | `burnedCents = 0`, `feeZat = 0`, `payee = null` |

**Who pays the fees** (the node's builder, `ycash-dd/src/yellowback/txbuilder.cpp` on
`upgrade/vault`; "pool fee" is the protocol fee since rpcversion 8): a **mint** pays the pool fee, any attestation fee and the network fee from the
wallet's own YEC on top of the collateral, which is locked whole (the funding covers every output
plus the network fee); a **redemption** pays its pool fee and the network fee from the collateral
(`collateralOut` is the vault value less the fees); a **claim** pays the pool fee, any attestation
fee and the network fee from the claimant's own YEC, because the vault's value goes into the
intents. The dialogs and the Claimable table's tooltip say the same.

**Fields a newer node adds** (the DigiByte v9.26.7 review's follow-ups; each is read when present and the
wallet keeps its earlier behaviour when an older node omits it, `// optional` in `src/yellowbackrpc.h`):
`yed_getbalance.spendableCents` (Send, Redeem, Renew and Claim gate on it); `yed_listpositions` /
`yed_getvault` `spendPending` + `spendTxid` (the vault row reads "Redemption pending (txid)" and offers
neither Redeem nor Renew; `vault-spend-pending` is explained); `yed_estimatecollateral.mintBlocked` +
`mintBlockedReason` (the Mint page names the refusal and keeps Mint off); `yed_estimatesend.networkFeeZat`;
`yed_listtransactions` `time`, `carrierTxid`, `mainTxid`, `carrierOutcome` (the Date column, the CSV
export, pending and failed rows in different colours, and the ordinary Transactions tab's carrier rows);
`yed_listaddresses [includeEmpty]` and `yed_getnewaddress [type] [label]` (the Receive page's past
addresses with the labels wallet.dat holds; an older node gets the client address book's labels, and a
label it refuses is kept there only); `too-many-coins`. The ordinary Transactions tab joins stock
`listtransactions` rows to `yed_listtransactions` by txid: a mint reads "Yellowback mint: collateral
locked", a YED payment "YED sent" / "YED received", and the YED column (also in its CSV export, as a
plain decimal) carries the YED each moved. The Yellowback Transactions page sorts by value and exports
CSV (plain-decimal dollars, ISO-8601 UTC dates, every txid); dates on screen follow the regional
settings. Closing YecWallet while a two-step action waits for its carrier asks first. The tab's colours
come from `YellowbackTheme` (light, or dark under the dark and matrix themes or a dark platform palette).

A claim of this wallet whose vault was cancelled (`yed_getvault` answers `vault-not-found`) is
listed on Pending claims with the sentence that its burn was re-issued to the claimant (CAN-1). Settings offers
`yed_sweepcarriers`, which reclaims carriers whose follow-up lapsed.

Refresh reads `yed_getinfo` and, when the index height moved, `yed_getstats`,
`yed_getactivation`, `yed_getbalance`, `yed_listpositions`, `yed_listclaimable`,
`yed_listtransactions 200 0`, `yed_getprice`, `yed_listattestors`, `yed_getselection`,
`yed_listvaults CLAIMING`, `set_getinfo` (the attestor set), `vault_getinfo` and `yed_getvault`
for this wallet's claims, on the stock `Controller`'s block-changed branch and after every
successful action.

**Mint limits.** The Mint gate distinguishes *paused* from *limited*.
`yed_getstats.mintableClasses` lists the term classes that can mint now, and `mintingAllowed` is
false whenever any halt bit is set or the supply cap is reached, so the wallet reads the two
together. Under a lone `GLOBAL_RATIO` halt, or once `yed_getinfo.supplyCapReached` is true with no
halt bit (the cap is soft above `params.recapRatioBps`), or both, minting is *limited* while
`mintableClasses` is non-empty: `YellowbackController::mintLimit()` explains which restriction
applies (the supply in circulation, the cap and its share of issued YEC value; the global ratio
and its floor), the Overview says "limited to class C" (the class whose base ratio reaches the recapitalisation floor), the cap row
reads "$26,000.00 of $25,000.00 cap — class C only" instead of a negative headroom, and the lock lengths of the other classes are
greyed out. `mintBlocker(cents, class)` lets a qualifying class through even when
`supplyCents + cents` exceeds the cap, and refuses the others by name; while the cap still has
room, an amount that would cross it is checked against the classes whose minimum ratio after the
volatility multiplier (`baseRatioBps × sigmaMultBps / 10⁴`) reaches the floor. An empty
`mintableClasses` (or any other halt bit) is *paused*. With `mintRequiresArmed` and the
attestation layer not ARMED, the Mint page and Renew are paused by name; a disabled class (an empty
term range) is not offered (none is disabled on the current parameters: A, B and C are enabled, D-IT-9); the
largest mint is `params.maxMintCents`, $100,000 (D-Q-24).

**Deadlines.** Every ACTIVE vault states its lock and claim heights with estimated dates (the
table and the action line). In the legacy height mode (a node without `inTermClaims`) the banner warns
persistently from `claimHeight − 1 day` (1,152 blocks); with in-term claims the claimable price decides
(the rpcversion 6 section below). The banner warns about the vault (a VOID one: release). Several such vaults share one banner line,
with each vault's warning in its tooltip. The banner area carries only warnings: the "consensus
rules since height N" line shows only while the upgrade is pending (once active, the Overview's
Rules row says it), and information lines (locked YED outputs, the node's own quote) sit at the
foot of the Overview. Every page scrolls rather than squeezing its rows. The trust statement is behind
the ⓘ button at the right of the sub-tabs and in Help > About.

**Plausibility.** Before any confirmation the wallet recomputes from `yed_getinfo.params` the protocol
fee (FEE-1′, rpcversion 8: the bands of `params.fees.protocol` on the debt, at the estimate's or the vault's
`pMint`), the early-redeem fee (IT-9′, of the debt at `pMint`), the attestor fee (AFEE-1′), `requiredZat`
(what the vault locks and what `maxCollateralZat` caps; rpcversion 8 dropped the `4 · FEE_MIN` floor), `refHeight = tip − REF_LAG` (one block of
slack), `lockHeight = refHeight + lockBlocks`, `claimHeight = lockHeight + GRACE`, the class and
its ratio, and refuses to send on any mismatch; a claim's figure and `minOutZat` floor are
`collateral − residual`, and `maxBurnCents` is the debt plus at most the sub-dollar remainder.

**Errors.** Node error strings are stable identifiers and are always shown verbatim
(`yed_x failed: <message>`); `YellowbackController::explainError` appends what the identifier
means for `yellowback-unhealthy`, `change-floor`, `not-a-yellowback-address`, `bad-address`,
`insufficient-yed`, `insufficient-yec`, `vault-locked`, `vault-not-active`, `vault-not-owned`,
`vault-not-found`, `claim-not-yet`, `claim-not-underwater`, `claim-out-below-min`,
`claim-burn-above-max`, `collateral-above-max`, the `mintpol-*` gates (including
`mintpol-unarmed`), `mint-unsatisfiable`, `mint-bad-lock`, `mint10-diverged`,
`bundle-insufficient`, `bundle-malformed`, `notice-standing`, `yellowback-no-attestor-set`,
`register-needs-admission`, `mempool-check-failed:<verdict>` and a locked wallet. A node that
lacks a command answers JSON-RPC `-32601`; the dialog reports that the node does not offer it.
`yellowback-unhealthy` from any call takes the whole tab down at once.

**Copy.** The wallet never describes Yellowback as "trustless" (CI: `grep -rn 'trustless' src/`)
and never mentions a federation. What enforcement means follows the upgrade's trust statement:
every full node checks, as Ycash consensus rules, that the collateral is released only against the
burn of the vault's debt: by the owner at any height (with the early-redeem fee before the lock
height), or, once the vault is under water at 125 % of its debt at the attested price, by anyone,
after a delay in which the attestor set can cancel a claim made at a wrong price. The QTest checks the Overview and every confirmation dialog for this
(`Harness::copyIsClean`: no "trustless", "federat", "abandon" or "enforcing pool").

**rpcversion 6: in-term claims (branch `upgrade/vault-in-term`; the workspace's
`docs/plans/yellowback-in-term-claims-plan.md` IT-7..IT-9).** When `yed_getinfo.params.inTermClaims` is
true the wallet judges a vault by the threshold, not by its heights: the owner may redeem at any
height, and before the lock height the redeem also pays the early-redeem fee
(`params.earlyRedeemFeeBps`, 5 / 2.5 / 1 % of the debt at the vault's mint price for class A / B / C, IT-9′); anyone may claim the
vault, in term too, once its collateral is under θ × debt at the claim price (`claimThresholdBps`,
125 %). On the Vaults page the Act-by cell names the vault's claimable-at price (`underwaterAt`),
turns orange with a "WARNING" while the tip's claim price is within 25 % above it
(`YellowbackPositionsModel::WARN_MARGIN_BPS`), and red with "CLAIMABLE NOW" once the node marks it
claimable; the banner carries the same warning instead of the claim-height deadline, and Renew is
offered from the lock height (earlier it would pay the early-redeem fee). The Redeem dialog asks the
node for `yed_estimateredeem` first, recomputes its fee (FEE-1 plus the early-redeem fee, floor, both
`0` under FEE-0; `checkEstimateRedeem`) and shows the early-redeem fee before the user confirms; a
quote that fails the check, a refusal the quote announces (`canRedeem: false`) or no quote at all
sends nothing. The Claim page lists every row `yed_listclaimable` returns but offers Claim only on
`claimable: true` rows (the others are grey, "not claimable: above $x"). The About text's collateral
sentence is the in-term promise (IT-8) verbatim, `YellowbackTab::inTermPromise()`;
`tests/check-rpc-contract.py --spec <node>/doc/yellowback-spec.md` checks it against the generated
spec's §8.1, and CI runs that on `upgrade/vault-in-term`. With `inTermClaims` false the wallet keeps
the height-based copy (the QTest's `infoLegacy()` cases).

**rpcversion 11: beta4, tag v2 (the workspace's `docs/plans/beta4/rpc-contract-delta.md` §4.14, decisions D-8,
D-10).** A miner's payout key may be post-quantum: `yed_gettag` / `yed_getprice.tag` gain `payoutScheme` (the wallet
reads neither), and every payee and payout address (`yed_getfeepayee`, `yed_getinfo.miner.payoutAddress`, the `payee` of
the mint, redeem and transaction calls) may be a plain post-quantum address (`sqf…`/`sqs…`, `tqf…`/`tqs…`, `rqf…`/`rqs…`).
The node builds every fee output (P2PKH or TX_PQPKH), so the wallet only shows them:
`YellowbackController::describePayee` names the scheme ("… (post-quantum, FN-DSA-512)"). The window is
`MIN_RPC_VERSION` 9 to `RPC_VERSION` 11; the contract copy is ycash-dd's rpcversion 11 one.

**rpcversion 10: beta3 (the workspace's `docs/plans/beta3/beta3-plan.md` R-1, decision B3-D5).** One step covering
the run's node additions: `getcoinbasetemplatefor`, `getblockchaininfo.transparentPools`, input addresses for
post-quantum spends, the `gettransaction` fee and the `-ydf` default. None changes a `yed_*` field the wallet reads,
so the handshake is no longer exact: the wallet accepts `YellowbackRpc::MIN_RPC_VERSION` 9 to
`YellowbackRpc::RPC_VERSION` 10 (a beta2 and a beta3 node); 8 and 11 disable the tab and name the numbers.
`RPC_VERSION` still equals the contract copy's `rpcversion` (`tests/check-rpc-contract.py`). The wallet reads no
`valuePools` entry (none by position).

The rpcversion 9 section, as it was written (9 is still accepted):

**rpcversion 9: scheme-visible post-quantum prefixes (decision D-9; the workspace's
`docs/plans/yellowback-pq-prefix-rpc-delta.md` §4.12 and quantum spec §4.1).** The wallet required `rpcversion` 9
(`YellowbackRpc::RPC_VERSION`; since 10, above, 9 and 10). A post-quantum address is Base58Check of a 3-byte version per network, coin and
scheme and the 32-byte key hash (53 characters), so its third character names the scheme (`f` FN-DSA-512, `s`
SLH-DSA-SHA2-128s): YED `ybf…`/`ybs…`, `ytf…`/`yts…`, `yrf…`/`yrs…`; plain YEC `sqf…`/`sqs…`, `tqf…`/`tqs…`,
`rqf…`/`rqs…`. `yed_getinfo.params.pqAddressVersion` and `params.pq.plainAddressVersion` are objects keyed by scheme
(`{"1": hex, "2": hex}`); `YellowbackController::pqPrefixes` / `plainPqPrefixes` derive one three-character prefix
from each (`prefixForVersion`), falling back to the compiled-in ones (`pqYedPrefixesOn`, `pqYecPrefixesOn`). The
first filter before `yed_validateaddress` (and `Settings::isPQTAddress`) refuses the pre-D-9 53-character form
(`yb5…`, `sq4…`); the node stays the authority.

**rpcversion 8: the fee structure (branch `q/fees` of `upgrade/quantum-vaults`; the workspace's
`docs/plans/yellowback-quantum-fees-spec.md` §1–§3 and `yellowback-quantum-fees-rpc-delta.md`, owner decisions
D-Q-23..D-Q-26).** That line's wallet required `rpcversion` 8 (now 9, above). What changed:
- **Protocol fee in dollars.** The fee to a quoting pool is dollars of the debt in marginal bands
  (`params.fees.protocol.bands`: 1.0 % to $1,000, 0.5 % to $10,000, 0.1 % above; `floorCents` $1), converted to
  YEC at the vault's stored mint price `pMint` and charged at the mint and again at the redeem (or claim).
  `YellowbackController::protocolFeeCentsFor` / `protocolFeeZatFor` are the node's `ProtocolFeeCents` /
  `ProtocolFeeZat`. The Mint page shows it from `yed_estimatefee <cents>` (checked by `checkEstimateFee`) in a
  "Protocol fee" row; the mint confirmation shows `protocolFeeCents` / `protocolFeeZat` of the estimate, says the
  redeem pays the same dollars again at the same price, and states the maximum mint ($100,000,
  `params.maxMintCents`, D-Q-24, every network: the $2,500 H-12 guard is gone).
- **Early-redeem fee of the debt.** `earlyRedeemFeeBps[class]` of the debt at `pMint` (IT-9′). The Vaults row,
  the Redeem page and the redeem confirmation show it in dollars and YEC beside the debt and say it disappears
  at the end of the term (the lockup report's recommendation).
- **`pMint` on every vault row**, a "Mint price" column and a line in the vault's tooltip; `yed_estimateredeem`
  must repeat the vault's own `pMint`.
- **Network fee** in dollars per KB at the attested price (`params.fees.network`: the Yellowback rate
  `yellowback.zatPerKB`, the flat floor `flatZat`, the cap `yellowback.maxTxFeeZat`):
  `YellowbackController::networkFeeZatFor` estimates the mint's and the ~8 KB redeem's (display only; the node
  prices the transaction).
- **`yed_getfeepayee <refHeight>`** (no collateral, no `feeZat`): the payee only. The redeem and the renew quote
  `yed_estimateredeem` on every node.
- **New refusals explained:** `mint-vault-share` (MINT-6b: one mint at most max(10 % of the supply cap, $10,000),
  also a mint-gate line from `params.supplyCap.maxVaultCents`), `mint-supply-cap`, `bad-mint-fee`,
  `bad-mint-amount`, matched bare or after `mempool-check-failed:`.

**rpcversion 7: post-quantum vault owners (branch `upgrade/quantum-vaults`; the workspace's
`docs/plans/yellowback-quantum-spec.md` §6.2 and `docs/plans/yellowback-quantum-clients.md` §2).** Every
vault's owner is an SLH-DSA-SHA2-128s key the node creates and keeps in `wallet.dat`; `yed_mint` keeps its
arguments. The node signs everything; the wallet holds no PQ code. What changed in the wallet:
- **Vault rows:** `ownerPubKey` and `ownerKeyId` are gone; `ownerScheme` (1 = SLH-DSA, 2 = Falcon),
  `ownerHash` (64 hex, byte order) and the 53-character `ownerAddress` replace them. The Vault tooltip
  names the owner as "Vault owner (post-quantum, SLH-DSA-SHA2-128s)" and says it is a vault identifier,
  never a YED receive address (survey C-10).
- **The owner's residual release** pays `TX_PQPKH(owner)` = `20 <ownerHash> OP_1|OP_2 OP_CHECKPQSIG`
  (`YellowbackController::pqpkhScriptFor`), always passed to `vault_release`: the node's own recipient
  search covers only the wallet's P2PKH keys, so even the owner's wallet names the script.
- **Addresses:** a Yellowback address is exactly 35 (P2PKH) or 53 (PQ) Base58 characters; the old
  26-40 guard refused every PQ address before `yed_validateaddress` saw it. The mainnet prefix is `yb`
  (owner decision D-Q-21). The prefixes come from the node's own version bytes
  (`yed_getinfo.params.addressVersion`, `pqAddressVersion`, `pq.plainAddressVersion`;
  `YellowbackController::prefixForVersion`), with the compiled-in `yb`/`yt`/`yr` and `sq`/`tq`/`rq` as the fallback
  (since rpcversion 9 the post-quantum ones carry the scheme letter: see the rpcversion 9 section).
  Plain-YEC PQ addresses (`sq…` / `tq…` / `rq…`, 53 characters, D-Q-20) hold YEC, never YED: the Send page
  refuses them as Ycash addresses, and the stock wallet's helpers (`Settings::isTAddress`) do not take them.
- **Receive** asks `yed_getnewaddress` for the holder type (`"p2pkh"` while `params.pq.falconActive` is
  false, `"pq"` after), never `"pqowner"`, and shows a 53-character reply only once `yed_validateaddress`
  reports it is not an SLH-DSA key. **Send** refuses an SLH-DSA (owner) recipient, and after Falcon an
  ordinary P2PKH recipient, which `TOK-PQ` would make an invalid transaction.
- **Fees and disclosure:** the Overview's Post-quantum row shows `params.pq` (schemes, Falcon state and
  height, `feeRateZatPerKB`) and the least fee of an owner spend, `max(feeZat, rate × 8.2 KB)` (ycash-dd's
  wallet fee; ycash6 also applies ZIP-317, so it charges more). The redeem confirmation names that
  size-priced network fee and the 0.25–0.6 s signing time; the mint confirmation carries the
  post-quantum disclosure (`YellowbackController::pqDisclosure()`: spend authority only; Sapling,
  attestors, pools and pre-Falcon holders stay elliptic-curve; no hardware wallet, watch-only or xpub).
  The early-redeem fee is shown in dollars at the claim price beside the debt, as the price-rise lockup
  investigation recommends (after a large rise it can exceed the debt; waiting until the lock height
  removes it).
- **Contract:** `docs/yellowback-rpc-contract.json` is the node's quantum copy (`make spec-quantum`;
  `make spec-check-quantum` with `EXTRACT_SPEC_WALLET_DIR` checks it). The release must bundle an
  rpcversion-7 `ycashd` (`build.sh --package --ycashd`): node and wallet move in lockstep (survey C-11).

## Testing

```bash
cd yecwallet-dd
cmake -S . -B build -DCMAKE_PREFIX_PATH=$(brew --prefix qt) && cmake --build build
QT_QPA_PLATFORM=offscreen build/bin/yellowback_test        # offline cases; the devnet cases QSKIP
QT_QPA_PLATFORM=offscreen build/bin/nodecompat_test        # v4.5.0 / 6.20.0 call shapes (loopback mock ycashd)
QT_QPA_PLATFORM=offscreen build/bin/nodedatacheck_test     # the data directory upgrade check
QT_QPA_PLATFORM=offscreen build/bin/connection_test        # the generated ycash.conf rpcpassword (audit 06/W-1)
QT_QPA_PLATFORM=offscreen build/bin/featuregate_test       # which upgrades the network has, from getblockchaininfo
QT_QPA_PLATFORM=offscreen build/bin/hideinactive_test      # what the wallet shows of them (MainWindow, loopback mock ycashd)
HIDEINACTIVE_CONF=<ycash.conf> HIDEINACTIVE_EXPECT=none QT_QPA_PLATFORM=offscreen build/bin/hideinactive_test realNode   # a node of your own; "vault" where it has a Vault height
python3 tests/check-rpc-contract.py                        # yellowbackrpc.h vs docs/yellowback-rpc-contract.json
python3 tests/check-rpc-contract.py --spec ../ycash-dd/doc/yellowback-spec.md   # in-term line: the disclosure is IT-8 verbatim
grep -rn 'trustless' src/ | { ! grep .; }
```

The offline cases (plan §4.8, N28) feed canned `yed_*` replies — the contract's example values —
through `YellowbackController::feed()` for the screens and through
`YellowbackController::setTransport()` (a fake `Connection`) for the dialogs, and capture the
confirmation and notice copy through `YellowbackTab::confirmFn` / `noticeFn`. They cover the
banner for every activation state, the Overview, the Vaults rows (ACTIVE, VOID, abandoned,
CLOSED, CLAIMED), the claim list, the transaction types, class derivation for lock lengths
47/48/96/97/144/145/240/241, and each dialog with its result and its error identifiers.

The four devnet cases run only with `YELLOWBACK_DEVNET_DIR=<the devnet's --dir>` set; they read
`rpcuser`, `rpcpassword` and `rpcport` from `<dir>/node0/ycash.conf` (the same file the GUI reads
through `--conf`) and post JSON-RPC to node 0 directly, because the test has no `MainWindow` for
`Connection::doRPCSafe`. They expect the default `yellowback-devnet up` (vault upgrade active,
ARMED, three attestors in the YED attestor set) built from an `upgrade/vault` tree:

- `devnetEndToEnd`: mint → send → redeem.
- `devnetMintAndRenew`: mint, wait for the lock height, Renew from the Vaults page.
- `devnetClaimReleaseAndCancel`: two vaults minted at $50, the market crashed; one claim is
  released after `CLAIM_DELAY` on the Pending claims page, the other is cancelled by node 5's
  attestor wallet before it matures, with a co-signature from node 5 or, when its agent attested
  the crash at the claim's reference height, pasted from node 6 or 7 (the vault is ACTIVE again,
  the claimant's burn is re-issued to it).
- `devnetAttestedMintNoticeAndEmergencyClaim`: mints while ARMED, crashes the price, posts a claim
  notice and claims by the emergency clause.

Every mint, notice and claim is the two-step: the reply names only the carrier, and the test mines
a block at a time (`DevnetTransport::awaitTwoStep`) until the wallet's follow-up posts the result.
Each case starts from $50 with full price windows and a fresh bundle (`restoreMarket`,
`waitFresh`); the crash moves the attestors' price files and the pools' quotes together
(`DevnetTransport::setMarketPrice`, as `yellowback-devnet price` does). Run them in order on a
fresh devnet. Nothing leaves 127.0.0.1.

## Build status

| Item | Phase 0 (first session) | Now |
|---|---|---|
| Host | macOS 26.0 (Darwin 25.0.0), arm64, Apple clang 17.0.0 | same |
| CMake | not installed | `/opt/homebrew/bin/cmake` (+ ninja) |
| Qt 6 (system) | not installed | Homebrew `qt` at `/opt/homebrew/opt/qt` (Qt 6, with `Qt6::Test`) |
| Qt 6 (static, `build.sh`) | not attempted | **done** 2026-09-05: `bash build.sh macos-arm64 --package --ycashd ../ycash-dd/src/ycashd` builds static Qt 6.5.8 and produces `artifacts/macos-arm64-yecwallet-v4.5.0.dmg` with `ycashd` inside the bundle (see "Release build on macOS" below) |
| Build of the fork | blocked | **compiles**: `build/bin/yecwallet.app` and `build/bin/yellowback_test` |
| `yellowback_test` (QTest, offscreen) | not built | **passes** (54 offline cases at Phase 7b-b; the two devnet cases QSKIP without `YELLOWBACK_DEVNET_DIR`) |

Nothing was `brew install`ed by an agent session; the tools appeared on the host between the
two sessions. The development configuration is built with:

```bash
brew install cmake ninja qt            # Homebrew qt = Qt 6 with qtbase (Test), qttools (LinguistTools)
cd yecwallet-dd
cmake -S . -B build -G Ninja \
      -DCMAKE_PREFIX_PATH="$(brew --prefix qt)" \
      -DCMAKE_BUILD_TYPE=Debug
cmake --build build
# QTest target (only configured when Qt6::Test is found, plan H1):
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

The release configuration is unchanged: `./build.sh --package` builds the static Qt 6.5.8 and
links the wallet against it (`-no-feature-testlib`, so the test target is skipped there).

## Release build on macOS

```bash
brew install cmake ninja                       # Xcode Command Line Tools required
cd yecwallet-dd
bash build.sh macos-arm64 --package --ycashd ../ycash-dd/src/ycashd
```

`build.sh` compiles a static Qt 6.5.8 into `deps/` the first time (about 20 minutes on an
Apple Silicon laptop; skipped afterwards), builds the wallet against it, verifies no Qt dylib
is referenced, copies the given `ycashd` into `yecwallet.app/Contents/MacOS/` (the wallet starts
the node it finds beside its own executable, so `--package` without `--ycashd` ships a wallet with
no node and warns), and writes `artifacts/macos-arm64-yecwallet-v<version>.dmg` with the app and
an Applications shortcut. The `--ycashd` binary must match the target architecture; the script
checks with `lipo`.

Two host facts found on 2026-09-05 (macOS 26, Command Line Tools 26.2):

- **Apple removed the AGL framework from the macOS 26 SDK, and Qt 6.5 links it.** Against the
  default SDK the Qt build fails with `ld: framework 'AGL' not found`. `build.sh` therefore picks
  the newest installed SDK that still ships `AGL.framework` (here `MacOSX15.4.sdk`, which the
  Command Line Tools keep alongside the current one) and exports `SDKROOT` for both the Qt and the
  wallet build; set `SDKROOT` yourself to override. The resulting binaries record SDK 15.4 and a
  minimum macOS of 11.0. Moving to a Qt release that no longer links AGL (6.8 or later) removes
  the need.
- The package is **ad-hoc signed** (`codesign` shows `Signature=adhoc`, no team): `build.sh`
  signs every binary in the app and checks it with `contrib/yecwallet-release/check-macos-adhoc.sh`.
  There is no Developer ID signature and no notarization (the Yellowback lead architect's
  decision), so Gatekeeper blocks the first launch of a downloaded copy; right-click → Open no
  longer gets past it on current macOS. What users do instead (System Settings → Privacy &
  Security → Open Anyway, or clearing the quarantine mark) is in
  [install-macos.md](install-macos.md).

## Trying it on one laptop: the devnet

`ycash-dd/contrib/yellowback/devnet/yellowback-devnet` (the same script ships in `ycash6`) builds a
private regtest network on one machine with the vault upgrade active and leaves it running: eight
nodes (0 the user wallet, 1 a stock node, 2–4 quoting pools, 5–7 attestors), a funded user
wallet, the YED attestor set created and the three attestors joined to it, and the price layer
**ARMED**, so minting is open. The node must be built from an `upgrade/vault` tree. Nothing
leaves 127.0.0.1 and no mainnet sync happens.

```bash
cd ycash-dd
PY=../.venv/bin/python                                  # the workspace venv has the test framework's deps
$PY contrib/yellowback/devnet/yellowback-devnet up      # about two minutes; prints the wallet command
$PY contrib/yellowback/devnet/yellowback-devnet wallet  # launches the built wallet against node 0
```

Options of `up`: `--dir` (default `~/yb-devnet`), `--portseed` (default 7; pick another when
other regtest nodes run on the machine), `--bitcoind <path>` (default `src/ycashd`), `--price`,
`--force`, `--role {user,attestor,pool}` (leave one seat for you; see the devnet's own
`contrib/yellowback/devnet/README.md`). `up` prints the wallet command
(`yecwallet --conf <dir>/node0/ycash.conf --no-embedded`). From then on Mint, Send, Redeem, Claim,
Release (Pending claims) and, on an attestor's node, Cancel and Heartbeat work from the
Yellowback tab.

| Command | What it does |
|---|---|
| `yellowback-devnet mine 10 [node]` | mines 10 blocks, round-robin on the quoting pools (or on one node) |
| `yellowback-devnet price 45` | moves the YEC/USD price for the pools and every attestor together |
| `yellowback-devnet status` | nodes and ports, the upgrade, minting state, pools and attestors |
| `yellowback-devnet check` | exits 0 iff the upgrade is active, minting is allowed, the pools are eligible and the layer is ARMED |
| `yellowback-devnet cli -- yed_listpositions` | `ycash-cli` against node 0 (`--node 5` for an attestor) |
| `yellowback-devnet wallet --node 5` | opens the wallet on an attestor's node (Attestors page, Cancel wrong-price claim) |
| `yellowback-devnet down` | stops the nodes; `down --wipe` also deletes the directory |

A class-A vault unlocks 48 blocks after its mint on regtest. To redeem: mint, `mine 48`, select
the vault on the Vaults page, Redeem. To see a claim: mint, crash the price
(`price --shock=-70%`, then mine), claim the vault on the Claim page; the claim waits
`CLAIM_DELAY` (10 blocks on regtest) on the Pending claims page, where an attestor's wallet can
cancel it and anyone can release it afterwards. The wallet QTest's devnet cases do the same.

## Attaching the GUI to a regtest playground node (plan H2)

No new options were added. The stock options already do it:

```bash
build/bin/yecwallet --conf <tmpdir>/node0/ycash.conf --no-embedded
```

`--conf` makes the wallet read `rpcuser`, `rpcpassword` and `rpcport` from that file
(`src/connection.cpp`, `ConnectionLoader::autoDetectZcashConf`), and `--no-embedded` stops it
from starting its own `ycashd` (`src/main.cpp`, `noembeddedOption`). The playground's per-node
conf (`test_framework/util.py`) writes exactly those keys. The QTest target attaches the same way.

## Two node lines: v4.5.0 and 6.20.0 (ycash6 plan Phase 7)

One wallet serves both ycashd lines. The node version is read once at connect and kept on the
`Connection` (`nodeVersion`): `ConnectionLoader::refreshZcashdState` first asks `getrescaninfo`;
a node that answers it is a v4.5.0-line node and the version stays 0, so **every call goes out
exactly as before**. A node that does not know it (6.20.0: "Method not found") is asked
`getinfo`, and `getinfo.version` (6200050 for 6.20.0; v4.5.0 reports 4050050) selects the
6.20.0 shapes when it is at least 6200000. `src/nodecompat.h` holds every difference:

| Call | v4.5.0 (unchanged) | 6.20.0 |
|---|---|---|
| `z_importivk` | `ivk, "yes"/"no", height, zaddr` | `ivk, zaddr, "yes"/"no", height` (`ref/ycash6/src/wallet/rpcdump.cpp:1180`) |
| `importprivkey` | `key, "", rescan, height` (Ycash-only 4th argument) | `key, "", rescan`. The server enforces 1-3 (`rpc/common.h:126`); a rescan always starts at genesis, so **the start-height optimisation is lost for WIF imports** (the shielded imports keep it) |
| `getrescaninfo` before every call (`Connection::doRPCSafe`) | yes; calls are held back while it reports a rescan | not sent (removed RPC); calls are held back while the wallet's own import is rescanning |
| Rescan progress after an import | polls `getrescaninfo` | the last import of a batch carries `rescan=true` and the node rescans before it answers: a busy dialog with the elapsed time is shown, the wallet's other calls are held back, and the reply (or its error) closes it (`MainWindow::doImportWithSyncRescan`, `Controller::beginSyncRescan`) |
| File → Rescan | `rescanblockchain <height>` | `rescanblockchain` is gone; with the embedded ycashd the menu offers to add `rescan=1` to `ycash.conf` and close (the stock `-rescan`, from genesis); `Controller::setConnection` removes the line at the next connect, as it already did. With an external ycashd it says to restart ycashd with `-rescan` |
| Fast sync (new `ycash.conf`) | written as `ibdskiptxverification=1` (was `fastsync=1`; v4.5.0 treats the two identically, `ref/ycash/src/init.cpp:1078-1079`). The conf is written before any node runs, so this is the one change that is not version-gated | `ibdskiptxverification=1` (the only name 6.20.0 knows). Either name is read back, and both are removed once synced |
| New Sprout address | allowed, but the UI never asks for one (`addNewZaddr` is only called for Sapling) | refused after Canopy; nothing to hide. `NodeCompat::canCreateSprout` is the guard should an option be added |

`build/bin/nodecompat_test` checks all of it offline: the v4.5.0 shapes against the literal JSON
the wallet sent before, the 6.20.0 shapes, and what actually goes over the wire on each line through
a real `Connection`/`ZcashdRPC` and a loopback mock ycashd. Its `devnetImports` case imports a WIF
and a Sapling ivk made on node 1 into node 0 of a running devnet (either line) when
`YELLOWBACK_DEVNET_DIR` is set.

### Packaging: the embedded node and an external one

There is no separate "noembed" build. `build.sh --package --ycashd PATH` copies one ycashd into
the package (macOS: `yecwallet.app/Contents/MacOS/ycashd`); without `--ycashd` the package ships no
node. At run time the wallet always first connects to the node its `ycash.conf` names
(`ConnectionLoader::doAutoConnect`); only when that connection is refused, and `--no-embedded`
was not given, does it start the ycashd beside its own executable, with no arguments, so on the
default datadir and conf (`startEmbeddedZcashd`). Whichever node answers, the version is read at
connect ("Two node lines" above), so a running v4.5.0 node is driven with the v4.5.0 shapes even by
a package that bundles 6.20.0.

The rule: **the package bundles the 6.20.0 ycashd (`ycash6`)**; with `--no-embedded`, or whenever a
node is already running on the conf's port, the wallet drives whichever line answers. Verified
headless (`QT_QPA_PLATFORM=offscreen`, 2026-10-01, the development build with Homebrew Qt: the
static release build links only the `cocoa` platform plugin, so the packaged binary cannot run
offscreen): embedded 6.20.0 on a fresh regtest datadir ("ycashd 6200050: using the Ycash 6.20.0
RPC shapes", "ycashd is online"); `--no-embedded --conf` against a 6.20.0 devnet node (the same
two lines) and against a v4.5.0 devnet node ("ycashd is online", v4.5.0 shapes).

Risks of an embedded 6.20.0 node:

- **An existing v4.5.0 datadir is upgraded one way.** 6.20.0 cannot read the v4.5.0 block index
  (`LoadBlockIndex() : failed to read value`, "Please restart with -reindex to recover"). After a
  6.20.0 reindex, v4.5.0 refuses the datadir ("Error loading block database", or `block index
  inconsistency detected (post-Heartwood; hashLightClientRoot ... != hashChainHistoryRoot ...)`)
  until it reindexes in turn; the wallet.dat keys survive both ways. On mainnet that is a full
  reindex each way. Verified on regtest with both binaries. The wallet now warns first (below).

- **`ycash.conf` differences.** `fastsync` is `ibdskiptxverification` on 6.20.0 (handled, see the
  table above); Yellowback needs no `ycash.conf` key on either line: it is on wherever
  the vault upgrade and the YED attestor set are configured (on regtest `nuparams=6d5b7a31:<h>`
  and `yellowbackattestorset=<setid>`, the same keys on both lines). 6.20.0 keeps every zcashd-deprecated RPC the
  wallet calls enabled by default (`ref/ycash6/src/deprecation.h`, `DEFAULT_DENY_DEPRECATED` empty)
  and has no end-of-service height.
- **The startup version check** (`Controller::checkForUpdate`) compares `APP_VERSION` with the
  release tags of `YcashFoundation/yecwallet` on GitHub; it is not a node check. With
  `APP_VERSION` at 6.20.0, no upstream 4.x/5.x release is ever offered as an update.

### The upgrade warning (owner decision 2026-10-01)

**What a failed 6.20.0 start writes** (regtest, v4.5.0 datadir from `wt/backport` with 30 blocks,
then `ycash6/src/ycashd` on it; sha256 + mtime of every file before and after): `wallet.dat`,
`peers.dat`, `banlist.dat`, `fee_estimates.dat` and `yellowback/` are untouched (6.20.0 stops
before it loads the wallet); `blocks/index` and `chainstate` are rewritten only by LevelDB's
open-time recovery (the `.log` folded into an `.ldb` table, new `MANIFEST`, `LOG` → `LOG.old`),
`database/log.0000000001` appears and `debug.log` grows. v4.5.0 then starts on that directory
without a reindex, same tip, same addresses. So the failed start is reversible; the reindex is
the point of no return. The wallet still asks before it starts the node at all, so that Quit
leaves the directory byte-identical.

**When.** `ConnectionLoader::doAutoConnect`, after the connection to the conf's node was
refused and before the first `startEmbeddedZcashd`: never with `--no-embedded`, never when a
node already answers, never when the bundled `ycashd --version` (which reads no conf and no
datadir) reports a version below 6.20.0.

**Detection** (`src/nodedatacheck.{h,cpp}`, no UI, `tests/nodedatacheck_test.cpp`). The network
data directory comes from the conf (`datadir=`, `testnet=1` → `testnet3/`, `regtest=1` →
`regtest/`, `wallet=`). Then, in order:

| State | Condition | Warn |
|---|---|---|
| `Fresh` | no `blocks/index` (or an empty one) | no |
| `Marked` | `<netdir>/yecwallet-node-version` names 6.20.0 or later | no |
| `Current` | `debug.log`: the last run that loaded the block index was 6.20.0 or later | no |
| `Older` | `debug.log`: the last run that loaded the block index was older (4.4.x, 4.5.0) | yes |
| `Unknown` | `blocks/index` present, no marker, `debug.log` says nothing | yes, once |

"Loaded" means a `Ycash version vX` line followed, in the same run, by the ` block index NNNms`
line both lines print only after `LoadBlockIndex` succeeded (`ref/ycash/src/init.cpp:916,1760`,
`ref/ycash6/src/init.cpp:1018,2013`), so a failed 6.20.0 start does not count; the last 16 MiB of
`debug.log` are read. A definitive check would read a `CDiskBlockIndex` record's leading client
version out of LevelDB, which the wallet cannot do without a LevelDB dependency. Limits: a
directory whose `debug.log` was deleted warns once even if it is already 6.20.0. The marker
records the acceptance, not the upgrade: a marker beside a `debug.log` whose last index loader is
still older than 6.20.0 (the user quit before the reindex started, or put an older `blocks/` back
that v4.5.0 then loaded) is `Older` again and the dialog returns with a line saying the upgrade
did not complete (audit F-2); a restored directory whose `debug.log` was not restored with it is
not caught. With `--conf PATH` naming a file other than the default `ycash.conf`, the embedded
node is started with `-conf=PATH`, so it reads the conf the check inspected and the `reindex=1`
the wallet appended (audit F-10); with the default conf it is started without arguments as before.

**The dialog** says the node data is upgraded, older YecWallet/ycashd versions need a full
reindex to use it afterwards, the reindex takes hours on mainnet, and `wallet.dat` keys are kept;
for `Unknown` it adds that nothing changes if the directory is already 6.20.0. The informative
text names the directory, its size and the free space on that disk and says a full copy is the
only way back without a reindex, which the wallet does not make. Buttons: **Back up wallet.dat
and continue** (copies it to `wallet.dat.yecwallet-backup-<yyyyMMdd-HHmmss>` next to it; a failed
copy starts nothing), **Continue without backup**, **Quit** (default Escape; starts nothing,
writes nothing). On continue the wallet writes the marker, and for `Older` also appends
`reindex=1` to `ycash.conf`, so the first start reindexes instead of failing
(`Controller::setConnection` removes it once the node answers). The old reaction to the
"-reindex" stderr line stays as the fallback (the `Unknown` case, or a marker write that failed).

**Test hooks.** `YECWALLET_UPGRADE_ANSWER=backup|continue|quit` answers the dialog without
showing it, but only when `YECWALLET_TEST_ISOLATE` is also set (audit F-5): in a normal run the
variable is ignored and logged. `YECWALLET_TEST_ISOLATE=1` keeps QSettings in an INI file under
`$HOME/.yecwallet-test-settings` and the log, labels, sent-tx store and Yellowback subscriber
conf under `$HOME/.yecwallet-test-appdata` (`Settings::appDataLocation`); without it, on macOS
both go to the real `~/Library` whatever `HOME` says.

**Verified** 2026-10-01, development build (Homebrew Qt 6.11), `QT_QPA_PLATFORM=offscreen
--headless`, scratch `HOME` holding a copy of the v4.5.0 regtest datadir, `ycash6/src/ycashd`
beside the binary: `quit` → the wallet exits 0, no ycashd started, the datadir byte-identical
(sha256, mtime, size, listing); `backup` → backup byte-identical to the pre-upgrade wallet.dat,
marker written, 6.20.0 reindexes on its first start ("Reindexing finished"), "ycashd is online",
height 30, the same t- and z-addresses, `reindex` gone from the conf, and a second start reads
the marker and does not warn; `continue` → the same without the backup; `--no-embedded` and an
already running v4.5.0 node → no check. v4.5.0 on the upgraded directory: "Error loading block
database", then with `-reindex` the same addresses.

## Network detection (plan H3)

`Controller::getInfoThenRefresh` sets testnet mode from `getinfo.testnet`, which a regtest node
reports as `false`. The stock tabs still work on regtest (regtest transparent addresses share the
testnet prefixes and pass `Settings::isTAddress`), but a Yellowback address check keyed on that flag
would pick the mainnet `ye` prefix. The Yellowback code therefore takes the network from
`yed_getinfo.network` (`main` / `test` / `regtest` → `ye` / `yt` / `yr`) and never reads
`Settings::isTestnet()` for anything Yellowback-specific (`YellowbackController::network()`).

## Verification status of the fork

The Yellowback code compiles cleanly against the system Qt 6 (`cmake --build build`, no warnings
in the Yellowback files) and the QTest target passes under `QT_QPA_PLATFORM=offscreen`. Every
action — mint, send, redeem, renew, claim, release, attestor cancel, heartbeat — is covered
offline against the contract's example values, and the devnet cases run mint → send → redeem,
mint → renew, and claim → release / claim → attestor cancel against a fresh vault-upgrade devnet
(105 offline and 4 devnet cases green); the GUI attaches with `--conf --no-embedded`.

## Conventions

- Naming: `Yellowback` for the system, `YED` for amounts, `yed_*` RPCs (workspace AGENTS.md rule 6); `DigiDollar` appears only in comments citing
  `ref/digibyte` files.
- Amounts: integer cents in code; `YellowbackFormat::cents` renders them.
- Heights: shown with an estimated date at 75 s per block, labelled as an estimate.
- Copy: the wallet never describes Yellowback as trustless or shielded (the CI grep
  `grep -rn 'trustless' src/`). It says "transparent" where a user might expect otherwise, states
  what enforcement means as the upgrade's trust statement does (consensus rules every upgraded
  node checks), and calls the fee to a quoting pool the "pool fee".
- Errors: node error strings are stable identifiers and are always shown verbatim.

## Where the code is

| File | What |
|---|---|
| `src/yellowbackrpc.h` | the RPC contract: every `yed_*` method name, result field, error identifier and displayed protocol constant; `RPC_VERSION = 5`; `tests/check-rpc-contract.py` parses its `// contract:` markers |
| `docs/yellowback-rpc-contract.json` | generated copy of the RPC contract (plan §4.5 / `ycash-dd/doc/yellowback-rpc.md`), written by the workspace `make spec`; the `wallet` CI job checks `yellowbackrpc.h` against it from Phase 7b |
| `src/yellowbackcontroller.{cpp,h}` | `YellowbackController`: all `yed_*` calls through `Connection::doRPCSafe`; availability (enabled, rpcversion, synced, healthy), cached info/stats/activation/balance, mint gate reasons, `classForLock`, `explainError`, `parseChangeFloor`, `setTransport` (the test's fake Connection). Driven from `Controller::setConnection`, the block-changed branch of `Controller::getInfoThenRefresh`, and `Controller::watchTxStatus` |
| `src/yellowbackmodels.{cpp,h}` | `YellowbackPosition` / `YellowbackClaimable` / `YellowbackTx` records, tolerant JSON readers, formatting helpers, the positions, claimable and transactions table models |
| `src/yellowbacktab.{cpp,h,ui}` + `src/yellowback{overview,receive,send,mint,positions,claim,transactions,redeem,attestors,settings}.ui` | the Yellowback tab (index 4 of the main tab bar, after Transactions) and its eleven sub-pages (Overview, Receive, Send, Mint, Vaults, Claim, Pending claims, Transactions, Redeem, Attestors, Settings); the action flows and their confirmation dialogs (`confirmFn`/`noticeFn` for the test) |
| `src/vaultrpc.h` | rpcversion 5: the vault primitive RPCs the wallet calls (`set_getinfo`, `set_heartbeat`, `vault_release`, `set_signcancel`, `vault_send`, `vault_getinfo`; a YED claim's cancel is built with `yed_buildcancel`, in `yellowbackrpc.h`) |
| `src/connection.{cpp,h}` | rpcversion 5: `createZcashConf` no longer writes `experimentalfeatures=1` / `yellowback=1` and the conf repair is gone (no flag gates YED) |
| `src/settings.{cpp,h}` | `yellowback/unitcents`, `yellowback/advanced`, `yellowback/backuppending`; `getYellowbackRpcVersion()` (the prototype's `yellowback/endpoints` key is no longer read) |
| `src/controller.{cpp,h}`, `src/mainwindow.{cpp,h}` | creation and the three hooks; tab registration; `setEZcashd` now finds the console tab by `indexOf` because index 4 is taken |
| `src/nodedatacheck.{cpp,h}`, `tests/nodedatacheck_test.cpp` | the one-way data directory upgrade check and its QTest (see "The upgrade warning"); the dialog is `ConnectionLoader::confirmNodeDataUpgrade` in `src/connection.cpp` |
| `src/connection.{cpp,h}` (`randomPassword`), `tests/connection_test.cpp` | the generated `ycash.conf` `rpcpassword`: 24 characters from `[0-9A-Za-z]`; the inherited generator indexed the alphabet with `sizeof` of the literal, so a NUL could truncate the password, and leaked its buffer (audit 06/W-1) |
| `src/nodecompat.h`, `tests/nodecompat_test.cpp` | the v4.5.0 / 6.20.0 call shapes (see "Two node lines") and their QTest |
| `CMakeLists.txt`, `tests/yellowbacktab_test.cpp`, `tests/check-rpc-contract.py` | source registration; the optional `yellowback_test` QTest target (`find_package(Qt6 OPTIONAL_COMPONENTS Test)`, skipped when `QT_STATIC`); the contract checker |
