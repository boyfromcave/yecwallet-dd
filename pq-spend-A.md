CHANGES NEEDED

Reviewer A, node RPC contract. Head `2b4ea41a5049361a7c4d73346ea593731bca0552`, base `616cf2d`.
Node: ycash6 `upgrade/pqready` `0f32cd2`. Second line: ycash-dd `upgrade/pqready` `5554fc1`.

Against ycash6 every argument position, null, type and answer field is right. Against ycash-dd every post-quantum spend is refused.

## Findings

### 1. should: a null fee is refused by ycash-dd, so Send, Max and Shield all fail there

- Wallet: `src/controller.cpp:176`, `src/pqspend.cpp:40`, `src/pqspend.cpp:41-45`.
- ycash-dd: `src/wallet/rpcwallet.cpp:4735` (z_sendmany), `:5463` (z_mergetoaddress), `:4972` (z_shieldcoinbase from a post-quantum address). Each tests only `params.size()`, then calls `params[n].get_real()`.
- `get_real()` on null throws "JSON value is not a number as expected" (`src/univalue/lib/univalue_get.cpp:124`). I compiled ycash-dd's univalue and ran it on `["rqf",[],1,null]`: size 4, then that error. `JSONRequest::parse` does not strip nulls. No ycash-dd node was run.
- Input: ycash-dd `upgrade/pqready`, an `rqf…` address with 5 YEC, Send 1. The call is refused. The same for Max and Shield. No coins move.
- The wallet accepts this node: it reports rpcversion 15, and README.md:67 names ycash-dd as supported.
- The z_sendmany null is older (#31, `7cb9e07`). The other two are new here.
- Fix without a memo: leave the last argument out. ycash6 reads an absent fee as null; ycash-dd reads it as the default and raises it for a post-quantum spend.
- Max with a memo: ycash-dd cannot take a memo with a default fee, because positions 3 to 5 must be numbers. Refuse it there with a text, or have the node accept null.

### 2. should: the Max refusal for mining rewards tells the user to do what the wallet or the node refuses

- `src/pqspend.cpp:80-81`: "Shield them from the Balance tab, or type the amount."
- Input A: `saplingNoDeposit.nextblock` true, step 2, an `rqs…` address with one 6.25 reward, Max. The text says to shield. The row menu has no Shield (run: "Copy address, Send from, View on block explorer").
- Input B: step 0, the same address, Max. The text says to type the amount. The wallet then sends `z_sendmany` with 1 YEC to an s-address. Before step 1 the node spends such coins only to shielded recipients and without change (z_sendmany help), so it refuses.
- `refusal()` does not get the step or the no-deposit state. `actions()` does. Name only the way that is open.

### 3. should: the Max and Shield dialogs count coins that the node will not move

- `src/pqspend.cpp:16-28` (`readCoins`), `src/sendtab.cpp:435`, note at `src/pqspend.cpp:109`.
- The wallet calls `listunspent [0]`, so coins with 0 confirmations are in the sum. `z_mergetoaddress` selects with `fOnlyConfirmed` true (ycash6 `rpcwallet.cpp:8685`): an unconfirmed coin from someone else is not trusted and is left out. It is not counted in `remainingUTXOs` either.
- Input: `rqf…` with 3 YEC confirmed and 2 YEC just received, Max. The dialog says "5 YEC" and "All coins of this address" (run). By the node's code 3 YEC less the fee move, and nothing says that 2 stay.
- The wallet's own 0-confirmation change is trusted and does move, so a plain filter on confirmations is not exact. Say in the note that unconfirmed receipts are left out, or show the amount apart as is done for rewards.

### 4. should: eight rules have no test

See faults 11 and 14 to 20 below. The ones that matter most:
- 17: after a failed step the next step must not start.
- 14: post-quantum state is dropped on a change of node.
- 16: no Shield without a Sapling address.
- 11: before step 1, an address with rewards and other coins keeps Send.

### 5. nit: Shield stops at rewards smaller than the fee

- `src/sendtab.cpp:760-769`. Input: rewards of 0.001 YEC, a price that makes the fee 0.018, and 5 YEC of other coins. `z_shieldcoinbase` answers "Insufficient coinbase funds". The 5 YEC are never offered for shielding by this menu item. Max to a y-address still works.

### 6. nit: the fee field can show a number for a post-quantum address

- `src/sendtab.cpp:176-179`. By reading: the only address is `rqf…`, it is emptied, the from list becomes empty, the user presses Cancel (the field gets 0.00001), then coins arrive. `sendSource` is still post-quantum, so `recalcFee` is not called. The null fee is still sent.

### 7. nit: a comment lost its function

- `src/controller.cpp:1166-1169`: "Get a Sapling address from the user's wallet" now stands above `forgetPostQuantum`. It belongs to `getDefaultSaplingAddress`.

## The changed line in tests/yellowbacktab_test.cpp

Right. `isTAddress` of a mainnet `sqf…` was true only because it starts with "s"; `tqf…` and `rqf…` were always false. The new value makes the three networks equal. The two Yellowback users that change are right too: the node's `yed_redeem` and `yed_claim` refuse a post-quantum `to` (`ParseAddressChoice(to, "to")` with `allowPQ` false, ycash6 `src/yellowback/txbuilder.cpp:941` and `:1990`).

## Calls against the node

| Call | Sent | ycash6 | ycash-dd |
|---|---|---|---|
| z_sendmany | from, recipients, 1, null | right: minconf 3rd, fee 4th, null is the default and is raised to the size price; change returns to the address | null refused (finding 1) |
| z_mergetoaddress | [from], to, null | right: null default; limit 50; no coinbase | null refused |
| z_mergetoaddress with a memo | [from], to, null, null, null, hex | right: both limits take null; memo is 6th | null refused |
| z_shieldcoinbase | from, sapling, null | right: post-quantum source, one Sapling recipient, limit 50 | null refused |
| getnewaddress | "", "pq" or "pqslh" | right | same |
| gettransaction | txid | `fee` numeric, negative, absent when not known; all three handled | same |
| getblocktemplate | none | `pqcoinbase.step` 0, 1 or 2 for the next block; absent without a step 1 height | same |
| listunspent | 0 | `address`, `amount`, `generated`, `spendable`; immature rewards are not listed | same |
| getblockchaininfo | none | `saplingNoDeposit.height`, `.nextblock`; the object is absent without a height | object does not exist; never closed, which is right |
| dumpprivkey | not sent for a post-quantum address | the node refuses it; skipping is right | same |

Answer fields:
- `z_sendmany` answers a string. The other two answer an object with `opid`.
- Remaining coins: `remainingUTXOs` in both. The value is `remainingTransparentValue` (merge) and `remainingValue` (shield). All are read right.
- Coins too small to pay for their own input are not in `remainingUTXOs`, so the repeat ends.
- `getblockchaininfo` has no field for the step. `pqfeatures` is not read by this change. The author's use of `getblocktemplate` is justified. On testnet the step 0 window is real: PQREADY is at 510400, step 1 at 527008.
- A Yugen recipient of an amount works from a post-quantum address with a null fee (`YugenSendMany`). `z_mergetoaddress` takes none. The refusal of Max there is right.

## Users of isTAddress

| User | A post-quantum address now | Judgement |
|---|---|---|
| `controller.cpp:480` refreshAddresses | goes to its own list | right |
| `sendtab.cpp:303` shieldsChange (recalcFee, createTxFromSendPage) | no auto-shield, no extra Sapling output in the fee | right |
| `sendtab.cpp:537` confirmTx address text | shown in groups of 8 | right |
| `sendtab.cpp:649` no-deposit notice | not shown | right |
| `mainwindow.cpp:1354` Shield in the row menu | own rule in `PqSpend::actions` | right |
| `mainwindow.cpp:1375` block explorer | offered, by `isPQ` | right |
| `mainwindow.cpp:1828`, `:1862` updateTAddrCombo | not in the s-address list | right |
| `yellowbackcontroller.cpp:1132`, `:1140` YEC balance | counted, by `isPQTAddress` | right |
| `yellowbackcontroller.cpp:1174` redeem destinations | left out | right, the node refuses it |
| `yellowbacktab.cpp:2055` claim recipient | refused | right, the node refuses it |

The author's table is complete. `getDefaultTAddress` and "View all addresses" follow the s-address list and hold no post-quantum address.

## Planted faults: 16 of 24 caught

One at a time, each compiled apart from the tree and run against the whole `pqspend_test`. Lines are of `tests/pqspend_test.cpp`.

| # | Fault | Result |
|---|---|---|
| 1 | isTAddress takes a post-quantum address again | caught: addressClass 264, sendAnAmount 314, receive 542 |
| 2 | z_sendmany fee 0 in place of null | caught: sendAnAmount 315 |
| 3 | z_sendmany minconf 0 | caught: sendAnAmount 315 |
| 4 | z_mergetoaddress from as a string, not an array | caught: max 364, maxWithMemo 394, shield 452 |
| 5 | memo one position early | caught: maxWithMemo 394 |
| 6 | z_shieldcoinbase from as an array | caught: shield 452 |
| 7 | other coins shielded before the rewards | caught: shield 452 |
| 8 | remaining value of a merge read from `remainingValue` | caught: replies 284, max 368 |
| 9 | the negative sign of the fee kept | caught: replies 289, sendAnAmount 318 |
| 10 | coins with `spendable` false counted | caught: replies 278 |
| 11 | step 0: Send hidden also when the address has other coins | **not caught** |
| 12 | Shield gone before the no-deposit height | caught: saplingClosed 516 |
| 13 | the repeat shows the old amount | caught: max 368, shield 455 |
| 14 | addresses, coins and step kept on a change of node | **not caught** |
| 15 | the step asked for again after step 1 | **not caught** |
| 16 | Shield offered without a Sapling address | **not caught** |
| 17 | after a failed step the next step starts | **not caught** |
| 18 | the send form kept after a send | **not caught** |
| 19 | Shield from the row menu clears a half-typed send form | **not caught** |
| 20 | the no-deposit notice said once for all networks | **not caught** |
| 21 | post-quantum addresses of the node not listed | caught: receive 548, exportAllKeys 596 |
| 22 | export with post-quantum addresses only never ends | caught: exportAllKeys 603 |
| 23 | Max to two recipients | caught: maxRefusals 421 |
| 24 | getnewaddress arguments swapped | caught: receive 558 |

## What ran

- `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release` with ccache, then all targets, `yecwallet` included. GCC, Qt 6.4.2 from apt.
- `ctest -j4`: 7 of 7 suites passed. `pqspend_test`: 19 passed, 0 failed, 1 skipped (`realNode`).
- `tests/check-rpc-contract.py`: passes. The contract copy equals ycash6's.
- Probes of findings 2 and 3 in the wallet's window against the mock node.

## Not verified

- No real node was run, ycash6 or ycash-dd. The author's 13 regtest runs are a claim I did not repeat. Node behaviour is from the code.
- CI builds with Qt 6.5.3; this was 6.4.2. macOS and Windows were not built.
- koganyd was not read.
- Finding 6 is by reading only.
