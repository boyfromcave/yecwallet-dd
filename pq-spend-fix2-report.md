5e7355684593afe34b664be8d35185c042fbbef8

# Fix round 2 for b7/pq-spend

Every finding, follow-up and nit of pq-spend-C.md and pq-spend-D.md is closed. Two code commits on `bcde61b`, fast-forward.

What changes for the user:
- Max, and the second step of Shield, show "up to X YEC", X being the whole balance of the address without its rewards and unconfirmed incoming coins. The dialog says that only the node knows the exact amount. The status bar shows the amount and the fee that the node reports after the send.
- A confirmed Max or Shield is made, or the user is told that it was not. A later click no longer replaces it.

## Findings

Tests are in `tests/pqspend_test.cpp` unless named. F numbers are the planted faults below.

| # | Finding | Fix | Test (line) | Fault caught |
|---|---|---|---|---|
| 1 | C1, D1 should: the dialog can show far less than the node moves | The sum of the first 50 coins is gone. The dialog shows all other coins as "up to", and says why. Without "up to" only for one confirmed coin, and for rewards. `src/pqspend.cpp:45-50`, `:142`, `src/sendtab.cpp:599` | `smallCoinsFirst` for Max and Shield (696): 50 coins of 0.0002 first, then 10 of 100; the dialog says 1000.01, the result line 1000. `atMost` (714) | F101, F102, F105, F129 |
| 2 | D2 should: a confirmed Max or Shield is dropped by another send | From the confirm on, nothing replaces the run. The status bar says that it still waits. `src/sendtab.cpp:825` | `confirmedIsNotReplaced` (800): Max and Shield, each followed by Send, Max, Shield, with a late node. `confirmedAndNotSent` (828): if it fails, the user is told | F106, F128 |
| 3 | D2, smaller: the late call wipes what the user typed | The form is emptied only if it is still that of the click. `src/sendtab.cpp:760`, `:834` | `typedDuringTheWait` (864): source, recipient, memo, amount, second recipient, and nothing | F107, F108, F133, F134, F135 |
| 4 | C follow-up 1, D 7: unconfirmed coins of others and the 50 | They are neither in the amount nor counted. `src/pqspend.cpp:27` | `atMost` | F104 |
| 5 | C 2, D 5: a click during a running Max or Shield | Test only | `sendBetweenTwoSteps` (889) | F117 |
| 6 | C 3: the test depends on the order of the replies | Test only; the own change is answered last | `ownChangeIsAnsweredLast` (755) | F114 |
| 7 | C 4, D 8: which refusal lets the next step follow | Test only | `leavesNextStep` (1001) | F118, F119 |
| 8 | C 4, D 9: Max when the source is gone, from an ordinary address | Test only | `maxOfAnOrdinaryAddressThatIsGone` (1119) | F120, F121 |
| 9 | C 4: a coin without `confirmations` | Test only | `atMost` | F124 |
| 10 | C 4: step 2 read as "not known" | Test only | `stepNoLongerAnswered` (1313) | F125 |
| 11 | C 4, D 11: the balance tooltip | Test only | `balanceTooltip` (985) | F123 |
| 12 | C 5 nit: own change stays with `-spendzeroconfchange=0` | With such a coin the amount is "up to" | `atMost` | F103 |
| 13 | C 6 nit: `gettransaction` fails for own change | A transaction without an answer counts: the amount is never too low. `src/zcashdrpc.cpp:138` | `ownChangeIsAnsweredLast` | F113 |
| 14 | C 7 nit: calls dropped by a rescan, without a word | The drop is reported: "The wallet is rescanning. Try again when the rescan is done." For Send, Max and Shield, on both node lines. `src/connection.cpp:1006`, `:1024`, `src/zcashdrpc.cpp:123`, `:400` | `clickedDuringARescan` (958), `aHeldBackSendIsAnError` in `tests/nodecompat_test.cpp` (333) | F111, F112, F131 |
| 15 | D 1: a decimal comma is dropped, 1,5 becomes 15 | A comma becomes a point in the amount and fee fields. `src/sendtab.cpp:14` | `decimalComma` (1010) | F126 |
| 16 | D 2: the no-deposit height between two Shield steps | The height is looked at before each dialog and each call. The user is told what was not sent. `src/sendtab.cpp:812` | `saplingClosesDuringAShield` (934) | F110, F127 |
| 17 | D 3: coins remain by the node's answer, the balance has none | The user is told, and the result line of the send stays. `src/sendtab.cpp:803` | `leftButNotListed` (919) | F109, F132 |
| 18 | D 4: a smaller amount after the dialog | Test only | `smallerAmountUnderTheDialog` (778) | F115 |
| 19 | D 6: the read error of a replaced click | Test only | `replacedBeforeTheDialog` (844) | F116 |
| 20 | D 10: a confirmed step is gone and another follows | The message now names the amount that was not sent. `src/sendtab.cpp`, `askStep` | `confirmedStepIsGone` (905) | F122 |

## Planted faults: 82 of 82 caught

They were compiled into a copy of the tree, each behind an environment variable, one at a time, each run against its named test. With none on, the copy passes the whole `pqspend_test`. The pushed tree never held them.

35 new:

| F | Fault | F | Fault |
|---|---|---|---|
| 101 | the sum of the first 50 coins again | 119 | any refusal with "coinbase" lets the next step follow |
| 102 | the upper bound shown as certain | 120 | Max unticked for ordinary addresses too |
| 103 | own unconfirmed change shown as certain | 121 | Max stays from an ordinary to a post-quantum address |
| 104 | unconfirmed coins of others counted | 122 | a confirmed step that is gone is silent |
| 105 | the limit is 49 | 123 | the tooltip for Max and Shield |
| 106 | a later click replaces a confirmed run | 124 | no `confirmations` means unconfirmed |
| 107 | the form always wiped | 125 | step 2 not known |
| 108 | an unticked Max not noticed | 126 | the comma dropped |
| 109 | remaining coins that are not listed: silent | 127 | the height stops transparent recipients too |
| 110 | the no-deposit height not looked at | 128 | no word that a confirmed run waits |
| 111 | a drop by the wallet's import is silent | 129 | the dollar amount shown as certain |
| 112 | the same, while transactions are looked up | 130 | all rewards, not the 50 largest |
| 113 | a transaction without an answer left out | 131 | a drop on a v4.5.0 node is silent |
| 114 | the first `gettransaction` answer is enough | 132 | the result line overwritten |
| 115 | a smaller amount sent without a new dialog | 133 | a changed source not noticed |
| 116 | the error of a replaced click shown | 134 | a changed memo not noticed |
| 117 | a run that made a call can be replaced | 135 | a changed recipient not noticed |
| 118 | "Insufficient coinbase funds" continues a Merge too | | |

Earlier list: 47 of its 48 faults were planted again, written anew from their descriptions, and all 47 are caught. F11 (no limit of 50 for other coins) was not: that limit is what finding 1 removes.

First run: fault 108, then "a changed amount not noticed", survived. The amount in the comparison was superfluous, because the user has to untick Max to type one. It was removed, each field got its own test row, and all 82 were run again on the final code.

## What ran

- Release build of all targets, `yecwallet` too. GCC, Qt 6.4.2, Ubuntu 24.04. No errors.
- `ctest -j2` on the final code head: 7 of 7 suites pass, 0 fail. All together: 327 passed, 0 failed, 8 skipped.
- Passed/skipped: pqspend 76/1 (`realNode`, needs a node), yellowback 128/4, hideinactive 47/1, featuregate 38/0, nodedatacheck 16/1, nodecompat 14/1, connection 8/0.
- `tests/check-rpc-contract.py`: matches, rpcversion 15.

## Deviations

1. **Null fee.** Not changed, as the lead decided. ycash-dd `upgrade/pqready` refuses Send, Max and Shield from a post-quantum address. The user sees the node's text and no coins move. The calls have the same form as before.
2. **"Up to" from two coins on, not from 51.** The node can leave out a small coin at any count, at a price the wallet does not know.
3. **Upper bound.** "The whole balance" is what this call can take. Mining rewards and unconfirmed incoming coins are not in it; the note names both.
4. **Rewards keep an exact amount.** By the reading of C and D, `z_shieldcoinbase` skips no small coin and takes the 50 largest.
5. **A click before the dialog** still replaces an older one that is not confirmed. Nothing was confirmed, so nothing is said.
6. **Comma.** "1,234.56" typed with a thousands separator becomes 1.23456. The field and the dialog show it.
7. **Rescan message.** It covers every send of the wallet, not only those from post-quantum addresses.
8. **Existing tests changed.** `moreCoinsThanOneCallTakes` is now `moreRewardsThanOneCallTakes`: its part on other coins held the defect. `secondStepReadsTheBalance`, `amountChangesUnderTheDialog` and `unconfirmedCoins` expect "up to"; `amountChangesUnderTheDialog` also expects the new message. `stepNoLongerAnswered` is longer.

## Limits

- The second read and the call are two requests. A coin that arrives or confirms between them can go too, above the amount shown.
- If the wallet switches to another connection between the confirm and the call, the old connection drops its answers and the confirmed send ends without a message. Another send does not cause this. Found by reading, not fixed.
- An answer with HTTP 200 that is not JSON is handled wrongly in `Connection::doRPCDirect`: after the error it goes on with the unreadable answer. Old, for every call, not touched.
- If the node's answer has no `mergingTransparentValue` or `shieldingValue`, the result line shows the fee only. ycash6 gives both, by the reading of C.

## Not verified

- No real node was run: no ycash6, ycash-dd or kogany. The node's source was not read again in this round. Its choice of coins is as C and D read it, and the mock's answers are set to match.
- kogany's choice of coins.
- Qt 6.5, macOS, Windows and the repository's CI.
