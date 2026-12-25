CHANGES NEEDED

Reviewer B (adversarial inputs, planted faults). Branch `b7/pq-spend`, head `2b4ea41a5049361a7c4d73346ea593731bca0552`, base `616cf2d`.

No blocker. 3 should findings, 7 nits. No send without a confirmation dialog was found. No wrong source, destination or fee parameter was found.
The amount shown in the dialog can be wrong (findings 1 and 2). Eight rules that decide a call, an amount or a refusal have no test (finding 3).

Node behaviour is quoted from ycash6 `upgrade/pqready` `0f32cd2` (source read, not run). "Probe" is a test of mine against the author's mock node.

## Findings

### 1. should: the second step of Shield is confirmed with an old amount
`src/pqspend.cpp:100`, `src/mainwindow.cpp:1381`, `src/sendtab.cpp:753`

- `shieldSteps` takes both amounts when the menu is clicked. Step 2 (`z_mergetoaddress`) is asked only after step 1 has succeeded. That can take minutes.
- Input: an address with 6.25 YEC of rewards and 5 YEC of other coins. Choose Shield. While step 1 computes, 100 YEC arrives and a refresh runs.
- Result (probe): the wallet knows 105 YEC. The second dialog says "5 YEC". The call names no amount, so the node moves all 105.
- The reverse also holds: after a send from that address in between, the dialog shows too much.
- The note says "All coins", but the number beside the recipient is wrong, and the wallet has the right one.
- Fix: read `getPQCoins()` again when a not yet started Merge step is about to be confirmed. Add a test.

### 2. should: Max shows coins that the node will not move, and nothing says so afterwards
`src/pqspend.cpp:17-28`, `src/sendtab.cpp:435`

- The wallet asks `listunspent` with minconf 0. `readCoins` does not look at `confirmations`.
- `z_mergetoaddress` takes trusted coins only (`AvailableCoins(..., fOnlyConfirmed = true, ...)`, `rpcwallet.cpp:8685`). Unconfirmed coins from others are left out.
- It also leaves out each post-quantum coin worth no more than the fee of its own input (same function, "Audit A-M2").
- Neither kind is counted in `remainingUTXOs`, so the wallet does not ask again.
- Input: 1 YEC confirmed and 100 YEC incoming with 0 confirmations. Tick Max.
- Result (probe): the dialog says "101 YEC", "All coins of this address". By the node source, 1 YEC less the fee is sent. The status bar shows a txid and a fee, not the amount.
- The user can believe that 101 YEC was paid.
- The answer has `mergingTransparentValue` (and `shieldingValue`), the exact amount. The wallet ignores it.
- Fix: say in the note that coins not yet confirmed, and coins too small to pay for themselves, stay. Show the amount of the answer beside the fee. Own change with 0 confirmations is taken by the node, so a plain `confirmations > 0` filter is not exact.

### 3. should: rules that no test defends
Each fault below passes the pqspend, hideinactive, yellowback, nodecompat and featuregate suites. Numbers are those of the fault table.

| Fault | Rule without a test | Place |
|---|---|---|
| 4 | after a failed step, no later step is offered. The mock never answers "failed" | `src/sendtab.cpp:762` |
| 13 | a refresh updates the Max amount | `src/sendtab.cpp:165` |
| 15 | Max from an ordinary address stays `z_sendmany` | `src/sendtab.cpp:499` |
| 1 | the fee is read from the transaction just sent. The mock ignores the txid | `src/controller.cpp:924` |
| 8 | post-quantum coins, addresses and step are forgotten on a lost or new connection | `src/controller.cpp:119,205,1169` |
| 11, 12 | the form is cleared after the first confirm, and not by a repeat while the user types the next send | `src/sendtab.cpp:740` |
| 7, 22 | the fee field stays read-only for an ordinary address with custom fees off, and "Set by node" after the settings dialog | `src/sendtab.cpp:307`, `src/mainwindow.cpp:377` |
| 14 | no Shield without a y-address (else the recipient is an empty string) | `src/pqspend.cpp:65` |

The code is right in each case that I probed (4, 8, 11, 13, and the read-only state of 7). Only the tests are missing. Faults 2, 6, 9, 10 and 21 also survive; they are nits.

### 4. nit: a repeat can be confirmed as "0 YEC"
`src/pqspend.cpp:51`, `src/sendtab.cpp:756`. An answer with `remainingUTXOs: 7` and no usable value gives a dialog with "0 YEC", "All coins of this address" (probe). ycash6 always sends the value. Show "not known" instead of 0.

### 5. nit: an answer without an operation id is watched for ever
`src/pqspend.cpp:57`, `src/controller.cpp:912`. The answer `{"remainingUTXOs":0}` gives an empty id. The status bar stays at "Computing Tx: " and the loading sign does not go (probe). No error is shown. A null answer to `z_sendmany` takes the same path. The base threw here. Call `error` when the id is empty.

### 6. nit: a step 0 that was read once is kept when the node stops answering
`src/controller.cpp:1181`. `getblocktemplate` can fail, for example without peers. If the rule changes in that time, the row still hides Send (probe: the template fails, the row stays as for step 0). The Send tab still works. The reason text also says "can only be shielded" when Sapling is closed and Shield is hidden.

### 7. nit: Shield can do nothing without a word
`src/mainwindow.cpp:1367`. A row whose coins are all `spendable: false` offers Shield. The click gives no dialog, no call and no message (probe).

### 8. nit: a late fee reply overwrites a newer status message
`src/controller.cpp:924`. By reading: if the fee of call 1 arrives after call 2 is submitted, "Computing Tx" is replaced by the old txid.

### 9. nit: with Max ticked, a source that vanishes is replaced by another address and its whole balance
`src/sendtab.cpp:143-166`. Input: From is `rqf` (5 YEC), Max ticked. The coins of `rqf` are gone at the next refresh. The row jumps to `rqs` and the amount becomes 40 (probe). The jump is old behaviour. The new part is that Max follows it. The dialog does show the new source and amount. Untick Max when the source was not chosen by the user.

### 10. nit: `(int)` of a node number without a range check
`src/pqspend.cpp:54`, `src/zcashdrpc.cpp:399`. A value above 2^31 is undefined behaviour. No real node sends one.

## The changed line in `tests/yellowbacktab_test.cpp`
Not a weakened assertion. It is the same check with the opposite expected value, and the rule was reversed on purpose. `addressClass` in `pqspend_test` checks all six prefixes, and that an ordinary s-address is still one.

## What was tried and held (probes)

| Input | Result |
|---|---|
| a node that always reports 7 remaining coins, 5 confirms, then cancel | 5 calls, 6 dialogs, then stop |
| the operation fails while coins remain and a second step waits | one error, one call, no further dialog |
| From, recipient and amount changed while a Max is pending | the repeat has the old source and recipient, and its own dialog. The new form is not touched |
| connection lost with a post-quantum source, then only an s-address | coins and step are cleared. The fee is 0.00001 again, read-only as set, placeholder gone |
| Max after the balance changed from 5 to 7 | the field shows 7 |
| Max to another post-quantum, a Sapling, an s-address, or itself | the right `z_mergetoaddress` |
| Max to `tqf`, `sqf` (on regtest), `rqb` | refused, nothing sent |
| Max of 21000000, 0.1 + 0.2, 0.00000001 | 21000000, 0.3, 0.00000001 |
| amounts 20999999.99999999, 0.00000001, 0.12345678 | sent as exact strings |
| amount 0 | sent as "0". The wallet does not refuse it. The base has no such check either |
| `gettransaction` fee 0.02, "x", missing; answer null or `[]` | 0.02 is shown; else no fee and no crash |
| `getblocktemplate` as an array, step "0", method missing | step not known, both actions offered |
| `saplingNoDeposit` missing, or without `nextblock` | not closed. The node decides |
| memo with Max to Sapling (author's test) | sent as the 6th parameter |
| Export all private keys, with and without other addresses (author's test) | post-quantum addresses skipped and named |

## Planted faults: 23 planted, 8 caught by a test, 15 survive

The faults were compiled in together and switched on one at a time by an environment variable. With none on, `pqspend_test` passes (19 passed, 1 skipped). None repeats a fault of the author's list on purpose.

| # | Fault | Caught by (`tests/pqspend_test.cpp`) |
|---|---|---|
| 1 | `gettransaction` asked for another txid | nothing |
| 2 | a positive fee shown as negative | nothing |
| 3 | the repeat shows the first amount again | `max` 368, `shield` 455 |
| 4 | the next steps go on after a failed step | nothing |
| 5 | Sapling counts as closed as soon as a height is known | `saplingClosed` 516 |
| 6 | a coin without `spendable` is left out | nothing |
| 7 | the fee field of an ordinary address is editable with custom fees off | nothing |
| 8 | post-quantum state is kept over a lost or new connection | nothing |
| 9 | the memo is sent with Max to a transparent address | nothing |
| 10 | the fee is read and shown for an ordinary source too | nothing |
| 11 | a repeat clears the form | nothing |
| 12 | the form is not cleared after a send | nothing |
| 13 | a refresh does not update the Max amount | nothing |
| 14 | Shield offered without a y-address | nothing |
| 15 | Max from an s-address or y-address uses `z_mergetoaddress` | nothing |
| 16 | a repeat drops the later steps | `shield` 452 |
| 17 | the step is not asked again after a 0 | `balanceRow` 495 |
| 18 | 1 or 2 remaining coins are ignored | `shield` 452 |
| 19 | the recipient is the source address | `max` 364, `maxWithMemo` 394, `shield` 452 |
| 20 | Shield on a post-quantum row fills the Send tab instead | `shield` 452 |
| 21 | the export text ignores post-quantum coins at an address that the node does not list | nothing |
| 22 | the settings dialog writes a fee for a post-quantum source | nothing |
| 23 | the Max refusals are off | `maxRefusals` 421 |

## What ran

- `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release` with ccache, all targets, on Ubuntu 24.04 with apt Qt 6.4.2. The CI workflow uses Ubuntu 22.04 and Qt 6.5.3.
- `ctest -j4` on the unchanged head: 7 of 7 suites pass, 0 fail.
- `pqspend_test`: 19 passed, 0 failed, 1 skipped (`realNode`).
- `tests/check-rpc-contract.py`: matches, rpcversion 15.
- 14 probe cases, each run by itself.
- The 15 surviving faults were run against `yellowback_test`, `hideinactive_test`, `nodecompat_test` and `featuregate_test` too.
- Several copies of `yellowback_test` ran at the same time there and share one settings file. Three of those runs failed (no fault, fault 1, fault 13). Run alone, all three pass: 128 passed, 0 failed, 4 skipped.

## Not verified

- No real node was run: no ycashd of any version, no ycash-dd, no kogany. The author's 13 regtest runs were not repeated.
- What the node does in finding 2 is read from its source, not observed.
- A switch from one live node to another was not run. Only the loss of the connection and the cleared state were.
- Qt 6.5, macOS, Windows, and the repository's CI.
- The author's 34 faults were not planted again.
