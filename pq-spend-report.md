**Ready.** Send, Max and shield from `sqf…`/`sqs…` addresses work at the fee the node sets. The whole ctest suite passes and 34 of 34 planted faults are caught. On a regtest ycashd 6.25.0-beta6 all 13 runs pass, 6 of them with an attested price. ycash-dd, kogany and a beta7 node were not run (see "Not run").

# CL-3: YecWallet spends from post-quantum addresses

Branch `b7/pq-spend`, base `upgrade/pqready` (`616cf2d`).

## What it does

| Action | Call | Fee sent |
|---|---|---|
| Send an amount | `z_sendmany`, change returns to the address, no auto-shield | null |
| Max | `z_mergetoaddress [[from], to, null]` (with a memo: two nulls, then the memo) | null |
| Shield, mining rewards | `z_shieldcoinbase [from, sapling, null]` | null |
| Shield, the other coins | `z_mergetoaddress`, after the rewards | null |

- Max and Shield ask again, with a new confirmation, while the node reports remaining coins.
- The fee paid is read from `gettransaction` and shown beside the txid. "Copy txid" copies the txid alone.
- The fee field is empty ("Set by node") and read-only for such an address.
- Before step 1 of the coinbase rule, a row with mining rewards only offers Shield and gives the reason.
- From the no-deposit height: no Shield on any row, no auto-shield of change. The confirm dialog says so once per network.
- Receive tab: a "Post-quantum" type; new addresses are Falcon or "SLH-DSA (larger, hash-based)".

## Files changed

New: `src/pqspend.h`, `src/pqspend.cpp`, `tests/pqspend_test.cpp`.
Changed: `CMakeLists.txt`, `src/controller.{h,cpp}`, `src/mainwindow.{h,cpp,ui}`, `src/sendtab.cpp`, `src/settings.{h,cpp}`, `src/zcashdrpc.{h,cpp}`, `tests/yellowbacktab_test.cpp` (one line).
Package files not needed: `src/balancestablemodel.cpp`, `src/nodecompat.h`.

## Users of `isTAddress`, now false for a post-quantum address

| User | Decision |
|---|---|
| `sendtab.cpp` `recalcFee` | through `shieldsChange`: no Sapling change output is counted; the fee field is empty |
| `sendtab.cpp` `createTxFromSendPage` | through `shieldsChange`: no auto-shield, change returns to the address |
| `sendtab.cpp` `confirmTx`, address text | shown in groups of 8 |
| `sendtab.cpp` `confirmTx`, no-deposit notice (new) | s-addresses only; auto-shield never applied to the others |
| `mainwindow.cpp` row menu, Shield | own path for a post-quantum row: Send from, Shield, or the reason |
| `mainwindow.cpp` row menu, block explorer | offered for both classes |
| `mainwindow.cpp` `updateTAddrCombo` (2 places) | left out of the s-address list; listed under "Post-quantum" |
| `controller.cpp` `refreshAddresses` | kept in a list of its own, so `getAllTAddresses` and the default s-address never hold one |
| `yellowbackcontroller.cpp` `yecBalance`, `confirmedYecIn` | no change: both already ask `isPQTAddress` too |
| `yellowbackcontroller.cpp` `transparentAddresses` | not edited; a mainnet `sqf…` is now left out, as `tqf…`/`rqf…` always were |
| `yellowbacktab.cpp` claim recipient | not edited; a mainnet `sqf…` is now refused, as `tqf…`/`rqf…` always were |

## Deviations and decisions

1. Existing test assertion changed (allowed by the lead): `tests/yellowbacktab_test.cpp:2802`, `QVERIFY(Settings::isTAddress(make("sqf", 53)))` is negated, because step 1 reverses it. No other existing assertion was changed.
2. Step 1 of the coinbase rule is not in `getblockchaininfo`. The wallet reads `getblocktemplate.pqcoinbase.step`, and asks only while an address holds mining rewards alone. When the node does not answer, Send and Shield are both offered and the node decides.
3. Max leaves mining rewards out, because `z_mergetoaddress` does. The dialog names the amount left out. An address with rewards alone gets a refusal that points to Shield.
4. Max to a Yugen address is refused by the wallet: `z_mergetoaddress` does not take one. An amount can still be typed.
5. "Export all private keys" now skips post-quantum addresses and says to back up `wallet.dat` for them. The node has no exportable key for them (`dumpprivkey` answers -3); by reading the code, the wallet would then have thrown on the missing key.
6. Rebuilding the from list on a refresh no longer counts as a change of address. Otherwise each refresh could overwrite a typed fee.
7. The attested fee is far higher than without a price (about 0.040 YEC for one SLH-DSA coin at $4.00). The user sees the number only after the send, as the package asks.

## Tests

- `ctest`: 100% tests passed, 0 tests failed out of 7 (all 7 suites, on the pushed head).
- `pqspend_test`: 19 passed, 0 failed, 1 skipped (`realNode`, which needs `PQSPEND_CONF`).
- Built with Qt 6.4.2, Ubuntu 24.04. The app target `yecwallet` builds too.

Real node, ycashd 6.25.0-beta6 release binary (SHA-256 checked against the release's `SHA256SUMS`), regtest, driven through the wallet's own window:

| Run | Falcon, fee in YEC | SLH-DSA, fee in YEC |
|---|---|---|
| Send, no price | 0.000055 | 0.00027 |
| Max, 2 coins, no price | 0.00011 | 0.000535 |
| Shield, 2 rewards then 1 coin, no price | 0.00012, then 0.000065 | 0.000545, then 0.00028 |
| Send, price $4.00 | 0.008635 | 0.04044 |
| Max, price $4.00 | 0.008415 | 0.04022 |
| Shield, price $4.00 | 0.018045 | 0.04985 |

- With the price live, the old flat fee (0.00001) was sent by hand and refused: "Fee 0.00001 is below the 0.04044 this post-quantum spend needs".
- 13th run: after the no-deposit height, a send from an s-address with auto-shield on succeeds and Shield is gone from the menu. This binary calls the option `-saplingwithdrawonlyheight`.

## Planted faults: 34 of 34 caught

One fault at a time, in a copy of the tree, running the named test.

| # | Rule | Test | Planted fault | Failing assertion (tests/pqspend_test.cpp) |
|---|---|---|---|---|
| 1 | a post-quantum address is not an s-address | `addressClass` | `src/settings.cpp`: `if (!isValidAddress(addr) \|\| isPQTAddress(addr)) return false; return addr.startsWith("s")` → `if (!isValidAddress(addr)) return false; return addr.startsWith("s")` | line 264: '!Settings::isTAddress(a)' returned FALSE. (sqf) |
| 2 | the fee of z_sendmany is null | `sendAnAmount` | `src/controller.cpp`: `params.push_back(nullptr);` → `params.push_back(tx.fee);` | line 315: Compared lists differ at index 0. |
| 3 | the fee field has no number and cannot be typed in | `sendAnAmount` | `src/sendtab.cpp`: `const bool byNode = Settings::isPQTAddress(ui->inputsCombo->currentText());` → `const bool byNode = false;` | line 308: Compared values are not the same |
| 4 | a refresh keeps a typed fee | `refreshKeepsATypedFee` | `src/sendtab.cpp`: `const bool wasBlocked = ui->inputsCombo->blockSignals(true);` → `const bool wasBlocked = ui->inputsCombo->blockSignals(false);` | line 348: Compared values are not the same |
| 5 | the fee paid is shown afterwards | `sendAnAmount` | `src/controller.cpp`: `if (!Settings::isPQTAddress(tx.fromAddr)) return;` → `return;` | line 318: 'ui()->statusBar->currentMessage().endsWith("(fee 0.000175 YEC)")' returned FALSE. (Tx submitted (right click to copy) txid: ccccc |
| 6 | the txid is copied without the fee | `sendAnAmount` | `src/mainwindow.cpp`: `.trimmed().section(' ', 0, 0);` → `.trimmed();` | line 326: Compared values are not the same |
| 7 | Max is z_mergetoaddress with a null fee | `max` | `src/pqspend.cpp`: `json::array({ json::array({ from }), to, nullptr })` → `json::array({ json::array({ from }), to, 0.00001 })` | line 364: Compared lists differ at index 0. |
| 8 | Max is not z_sendmany | `max` | `src/sendtab.cpp`: `tx.call = Tx::Merge;` → `tx.call = Tx::SendMany;` | line 364: Compared lists have different sizes. |
| 9 | Max leaves mining rewards out of the amount | `max` | `src/sendtab.cpp`: `rpc->getPQCoins().value(from).other)` → `rpc->getModel()->getAllBalances().value(from))` | line 361: Compared values are not the same |
| 10 | a memo goes with Max | `maxWithMemo` | `src/pqspend.cpp`: `p.push_back(memo.toStdString());` → `;` | line 394: Compared lists differ at index 0. |
| 11 | Max follows the from address | `maxFollowsTheSource` | `src/sendtab.cpp`: `if ((wasPQ \|\| isPQ) && ui->Max1->isChecked())` → `if (false)` | line 406: Compared values are not the same |
| 12 | asked again while coins remain | `max` | `src/sendtab.cpp`: `if (rest->coins > 0) {` → `if (false) {` | line 364: Compared lists have different sizes. |
| 13 | each call is confirmed by itself | `maxStopsWhenCancelled` | `src/sendtab.cpp`: `if (!confirmTx(tx)) return;` → `if (fromSendTab && !confirmTx(tx)) return;` | line 382: Compared values are not the same |
| 14 | Max pays one recipient only | `maxRefusals` | `src/pqspend.cpp`: `tx.toAddrs.size() != 1` → `tx.toAddrs.size() < 1` | line 421: Compared values are not the same |
| 15 | Max with mining rewards alone is refused | `maxRefusals` | `src/pqspend.cpp`: `if (coins.other <= 0 && coins.rewards > 0) return` → `if (false) return` | line 429: 'errors[1].contains("are mining rewards")' returned FALSE. (This address has no coins to send.) |
| 16 | Max to a Yugen address is refused | `maxRefusals` | `src/pqspend.cpp`: `if (Settings::isYugenAddress(tx.toAddrs[0].addr))` → `if (false)` | line 437: 'PqSpend::refusal(tx, { 0, 5 }).contains("cannot pay a Yugen address")' returned FALSE. () |
| 17 | Shield is z_shieldcoinbase with a null fee | `shield` | `src/pqspend.cpp`: `json::array({ from, to, nullptr });` → `json::array({ from, to, 0.00001 });` | line 452: Compared lists differ at index 0. |
| 18 | Shield moves the mining rewards | `shield` | `src/pqspend.cpp`: `add(Tx::ShieldRewards, coins.rewards);` → `(line removed)` | line 452: Compared lists have different sizes. |
| 19 | Shield moves the other coins too | `shield` | `src/pqspend.cpp`: `add(Tx::Merge, coins.other);` → `(line removed)` | line 452: Compared lists have different sizes. |
| 20 | mining rewards are told apart | `replies` | `src/pqspend.cpp`: `isTrue(it, "generated", false)` → `isTrue(it, "coinbase", false)` | line 279: Compared doubles are not the same (fuzzy compare) |
| 21 | before step 1 a row of rewards offers Shield only | `balanceRow` | `src/pqspend.cpp`: `coins.other <= 0 && step == 0)` → `coins.other <= 0 && step == 7)` | line 475: '!menu(RQS).contains(sendRqs) && menu(RQS).contains(SHIELD)' returned FALSE. () |
| 22 | an unknown step leaves it to the node | `balanceRow` | `src/pqspend.cpp`: `coins.other <= 0 && step == 0)` → `coins.other <= 0 && step.value_or(0) == 0)` | line 470: 'menu(RQS).contains(sendRqs)' returned FALSE. (the step is not known: the node decides) |
| 23 | a double-click sends from a post-quantum row | `balanceRow` | `src/mainwindow.cpp`: `if (!can.send) {` → `if (true) {` | line 490: Compared values are not the same |
| 24 | the step is asked for only when it matters | `coinbaseStepIsNotAskedForNothing` | `src/controller.cpp`: `if (needed) zrpc` → `zrpc` | line 506: Compared values are not the same |
| 25 | no Shield on a post-quantum row once Sapling is closed | `saplingClosed` | `src/pqspend.cpp`: `a.shield = !saplingClosed && haveSapling;` → `a.shield = haveSapling;` | line 521: '!menu(RQF).contains(SHIELD) && !menu(SADDR).contains(SHIELD)' returned FALSE. () |
| 26 | no Shield on an s-address row either | `saplingClosed` | `src/mainwindow.cpp`: `Settings::isTAddress(addr) && !rpc->isSaplingClosed()` → `Settings::isTAddress(addr)` | line 521: '!menu(RQF).contains(SHIELD) && !menu(SADDR).contains(SHIELD)' returned FALSE. () |
| 27 | no auto-shield of change once Sapling is closed | `saplingClosed` | `src/sendtab.cpp`: `&& !(rpc && rpc->isSaplingClosed());` → `;` | line 526: '!node->moves()[i].contains(SAPLING)' returned FALSE. (z_sendmany ["s1333333333333333333333333333333333",[{"address":"s13333333333 |
| 28 | that is said once | `saplingClosed` | `src/sendtab.cpp`: `QSettings().setValue(said, true);` → `(line removed)` | line 530: '!dialogs[1].contains("Sapling takes no more deposits")' returned FALSE. (s1333333333333333333333333333333333\|s133333333333333333 |
| 29 | the post-quantum addresses have their own list | `receive` | `src/controller.cpp`: `pqAddresses.push_back(addr);` → `newtaddresses->push_back(addr);` | line 542: Compared lists have different sizes. |
| 30 | a new address has the chosen scheme | `receive` | `src/mainwindow.cpp`: `currentIndex() == 1 ? "pqslh" : "pq"` → `currentIndex() == 2 ? "pqslh" : "pq"` | line 563: 'lastNew() == json::array({ "", "pqslh" })' returned FALSE. () |
| 31 | the type is offered only where it can be used | `receive` | `src/mainwindow.cpp`: `ui->rdioPQAddr->setVisible(show);` → `ui->rdioPQAddr->setVisible(true);` | line 580: '!ui()->rdioPQAddr->isVisible()' returned FALSE. () |
| 32 | no key export is offered for the type | `receive` | `src/mainwindow.cpp`: `ui->exportKey->setVisible(!checked);` → `(line removed)` | line 550: '!ui()->exportKey->isVisible() && !ui()->exportViewKey->isVisible() && !ui()->pb_export_ivk->isVisible()' returned FALSE. () |
| 33 | Export all keys skips post-quantum addresses | `exportAllKeys` | `src/zcashdrpc.cpp`: `addrs.removeIf([](const QString& a) { return Settings::isPQTAddress(a); });` → `(line removed)` | line 592: Compared values are not the same |
| 34 | Export all keys says what it leaves out | `exportAllKeys` | `src/mainwindow.cpp`: `(rpc->getAllPQAddresses().isEmpty() && rpc->getPQCoins().isEmpty() ? QString()` → `(true ? QString()` | line 596: 'others[0].contains("back up wallet.dat")' returned FALSE. (These are all the private keys for all the addresses in your wallet) |

## Not run

- ycash-dd and kogany nodes. A post-quantum source for `z_shieldcoinbase` on ycash-dd stays unverified; the wallet shows the node's text.
- A beta7 node: there is no released binary. `saplingNoDeposit` is tested with the mock; the real-node run used beta6's older name for it.
- "Remaining coins" on a real node (more than 50 coins of one address). It is tested with the mock only.
- A post-quantum send from a real mainnet or testnet node; `sqf…` is tested with the mock.
- Qt 6.5 or later, macOS, Windows, and the repository's CI (it runs on pull requests).
