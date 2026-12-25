bcde61be518c83edd5351708e041fe6d34e3d3c7

# Fix round for b7/pq-spend

All findings of A (7) and B (10) are closed, plus 6 untested rules that B lists as nits (row 17). Row 1 is closed as the lead decided: the calls stay as they are.
One code commit on `2b4ea41`, fast-forward.

What changed for the user: Max and Shield read the balance from the node before each dialog and again after it. With another amount, no call is made and the user is asked again.

## Findings

Tests are in `tests/pqspend_test.cpp`. F numbers are planted faults, listed below.

| # | Finding | Fix | Test (line) | Fault caught |
|---|---|---|---|---|
| 1 | A1 should: ycash-dd refuses a null fee | Calls not changed (Deviation 1). A refusal shows the node's words as plain text, no step follows, nothing is watched, and a new try works. `src/sendtab.cpp:822`, `src/zcashdrpc.cpp:94` | `refusedByTheNode` for Send, Max, Shield (502) | F1, F2, F3 |
| 2 | A2 should: the Max refusal names a closed way | It names only what is open for the address. `src/pqspend.cpp:108` | `maxRefusals` (451) | F35 |
| 3 | A3, B2 should: coins counted that the node leaves | Unconfirmed coins of others are not in the amount; the note names them. Own unconfirmed change is counted: the node gives a `fee` for it. The note says that very small coins stay. The status bar shows the amount of the node's answer. `src/pqspend.cpp:16`, `:137`, `src/zcashdrpc.cpp:122`, `src/controller.cpp:926` | `unconfirmedCoins` (650) | F7, F8, F9, F10 |
| 4 | B1 should: the second step has an old amount | Each step and each repeat reads the balance first. After the dialog it is read again; if the amount changed, no call and a new dialog that says so. `src/sendtab.cpp:753` | `secondStepReadsTheBalance` (560), `amountChangesUnderTheDialog` (578), `max` (391), `shield` (874) | F4, F5, F6 |
| 5 | Lead decision 2, found on the way: one call takes 50 coins, the dialog showed the sum of all | The dialog shows the coins of this call and names the rest. `src/pqspend.cpp:34`, `:39` | `moreCoinsThanOneCallTakes` (673) | F11, F12 |
| 6 | B3-4, A4-17: no step after a failed one | Test only | `noStepAfterAFailedOne` (531) | F13 |
| 7 | B3-13: a refresh updates Max | Test only | `maxAmounts` (739) | F14 |
| 8 | B3-15: Max from an ordinary address is `z_sendmany` | Test only | `maxAmounts` (739) | F15 |
| 9 | B3-1: the fee is that of the transaction sent | Test only; the mock now answers by txid | `feeOfTheTransactionSent` (721) | F16 |
| 10 | B3-8, A4-14: state forgotten with the connection | Test only | `forgottenWithTheConnection` (779) | F17, F18 |
| 11 | B3-11/12, A4-18/19: the form is cleared once, by its own send | Test only | `formIsClearedOnce` (801) | F19, F20, F21 |
| 12 | B3-7/22: the fee field is read-only, and "Set by node" after the settings | Test only | `feeField` (826) | F22, F23 |
| 13 | B3-14, A4-16: no Shield without a y-address | Test only | `balanceRow` (893) | F24 |
| 14 | A4-11: at step 0, other coins keep Send | Test only | `rowActions` (945) | F38 |
| 15 | A4-15: the step is not asked again after step 1 | Test only | `balanceRow` (893) | F39 |
| 16 | A4-20: the no-deposit notice is per network | Test only | `saplingClosed` (1008) | F40 |
| 17 | B faults 2, 6, 9, 10, 21 (22 is in row 12) | Test only | `replies` (299), `maxAmounts`, `sendAnAmount` (335), `exportAllKeys` (1093) | F41 to F45 |
| 18 | A5 nit: rewards below the fee stop Shield | After "Insufficient coinbase funds" the error is shown, then the other coins are asked for. `src/pqspend.cpp:133`, `src/sendtab.cpp:816` | `rewardsBelowTheirFee` (546) | F36 |
| 19 | A6 nit: a number in the fee field | The field is judged by what it shows. `src/sendtab.cpp:187` | `feeFieldAfterAnEmptyList` (857) | F37 |
| 20 | A7 nit: a comment lost its function | Moved back. `src/controller.cpp:1198` | none: a comment | none |
| 21 | B4 nit: a repeat as "0 YEC" | The amount comes from the balance, not from the answer. `src/sendtab.cpp:753` | `repeatWithoutAValue` (693) | F25 |
| 22 | B5 nit: an answer without an operation id | An error that points to the Transactions tab; nothing is watched. `src/controller.cpp:910` | `answerWithoutAnOperation` (704) | F26 |
| 23 | B6 nit: an old step 0 is kept | No answer means "not known". With Sapling closed, step 0 no longer hides Send. `src/zcashdrpc.cpp:412`, `src/pqspend.cpp:91` | `stepNoLongerAnswered` (956), `rowActions` | F27, F28 |
| 24 | B7 nit: Shield does nothing without a word | Not offered without spendable coins, with the reason. A click that finds none says so. `src/pqspend.cpp:84`, `src/sendtab.cpp:753` | `rowWithoutSpendableCoins` (979) | F29, F30 |
| 25 | B8 nit: a late fee reply | It is dropped when the status bar says something newer. `src/controller.cpp:929` | `feeOfTheTransactionSent` (721) | F31 |
| 26 | B9 nit: Max moves to another address | Max is unticked and the amount cleared when the source is gone. `src/sendtab.cpp:168` | `maxOfAnAddressThatIsGone` (763) | F32 |
| 27 | B10 nit: `(int)` without a range check | Both are bounded. `src/pqspend.cpp:73`, `src/zcashdrpc.cpp:425` | `replies`, `stepNoLongerAnswered` | F33, F34 |
| 28 | New paths of this fix | A balance that cannot be read is an error and no call. Two quick clicks give one dialog. No connection is an error, not silence. `src/sendtab.cpp:764`, `:787`, `src/zcashdrpc.cpp:386` | `balanceCannotBeRead` (617), `clickedTwice` (636) | F46, F47, F48 |

## Planted faults: 48 of 48 caught

They were compiled into a copy of the tree, each behind an environment variable, and switched on one at a time. With none on, the whole test passes. The pushed tree never held them.

| F | Fault | F | Fault |
|---|---|---|---|
| 1 | the network's error text in place of the node's | 25 | no repeat when the answer lacks values |
| 2 | the next step follows any refusal | 26 | an empty operation id is watched |
| 3 | the error is shown as rich text | 27 | a failed step query changes nothing |
| 4 | the amount comes from the last refresh | 28 | step 0 hides Send with Sapling closed |
| 5 | no second read after the dialog | 29 | Shield offered without spendable coins |
| 6 | a changed amount is sent anyway | 30 | no message when nothing can be moved |
| 7 | unconfirmed coins of others counted | 31 | a late fee replaces a newer message |
| 8 | own unconfirmed change not counted | 32 | Max stays when the source is gone |
| 9 | unconfirmed coins not named | 33 | step without a range check |
| 10 | the moved amount not shown | 34 | remaining count without a range check |
| 11 | no limit of 50 for other coins | 35 | the old refusal text always |
| 12 | rewards not sorted by size | 36 | small rewards stop Shield |
| 13 | the next step follows a failed operation | 37 | the fee field judged by the source only |
| 14 | a refresh leaves the Max amount | 38 | step 0 hides Send with other coins too |
| 15 | Max from an s-address merges | 39 | the step asked for after step 1 |
| 16 | the fee of another txid | 40 | one notice for all networks |
| 17 | state kept on a lost connection | 41 | a positive fee shown as negative |
| 18 | state kept on a new connection | 42 | a coin without `spendable` left out |
| 19 | the form not cleared | 43 | a memo sent to a transparent address |
| 20 | the form cleared by a repeat | 44 | the fee read for an ordinary source |
| 21 | Shield clears the form | 45 | the export text ignores unlisted addresses |
| 22 | the fee field editable with custom fees off | 46 | a failed balance read is silent |
| 23 | the settings write a fee | 47 | two clicks give two dialogs |
| 24 | Shield offered without a y-address | 48 | no connection is silent |

## What ran

- Release build of all targets, `yecwallet` too. GCC, Qt 6.4.2, Ubuntu 24.04. No errors.
- `ctest -j4` on the final code head: 7 of 7 suites pass, 0 fail.
- All suites together: 294 passed, 0 failed, 8 skipped.
- `pqspend_test`: 45 passed, 0 failed, 1 skipped (`realNode`, which needs a node). `yellowback_test`: 128 passed, 0 failed, 4 skipped.
- `tests/check-rpc-contract.py`: matches, rpcversion 15.
- 48 fault runs, one at a time, each on its named test: 48 fail as they should.

## Deviations

1. **A1, null fee.** The wallet still sends null, as the lead decided: ycash6 and kogany are the released nodes. On ycash-dd `upgrade/pqready` Send, Max and Shield from a post-quantum address are therefore refused with "JSON value is not a number as expected". The user sees that text and no coins move. The node line has to accept null.
2. **B1, B2: wider than asked.** The first dialog of Max and Shield reads the balance too, not only the later ones.
3. **Amount and fee.** The dialog shows the coins that leave the address. The recipient gets that less the fee, which only the node knows. The note says so.
4. **Very small coins.** The node leaves out a coin worth less than the fee it adds. That limit depends on the node's price, so the wallet cannot compute it. With such coins the dialog can be too high by their value. The note says it, and the status bar shows the node's figure after the send.
5. **50 coins.** The wallet copies ycash6's choice: the largest rewards first, other coins in the order of `listunspent`. Read in ycash6 `0f32cd2`. Another node may choose otherwise.
6. **A5 against "no step after a failed one".** The next step follows only the text "Insufficient coinbase funds" of a reward step. It has its own dialog.
7. **B4.** The proposal was "not known" in place of 0. The amount is now read from the balance, so it is known.
8. **B6 with Sapling closed.** Send is offered, not hidden with another reason: by ycash6's code rewards need no shielding from that height.
9. **Existing tests changed.** `max` and `shield`: the mock's balance now changes after a call. `maxStopsWhenCancelled`: one more queued answer. `replies`: `Rest.value` is gone, `Rest.moved` is checked.
10. **Tooltip.** The balance tooltip of the dialog is left out for Max and Shield, because its figure could be older than the amount.
11. **The form after a refusal** stays cleared, as before: the call was made.

## Not verified

- No real node was run: no ycash6, ycash-dd or kogany. Node behaviour is from ycash6's source. The refusal of ycash-dd is the mock's, with the text that reviewer A measured.
- kogany's choice of coins, and whether its `gettransaction` gives a `fee` for own transactions only.
- A payment that arrives between the second read and the call. Those are two requests, so a gap of milliseconds stays.
- Qt 6.5, macOS, Windows and the repository's CI.
