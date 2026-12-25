CHANGES NEEDED

Re-reader D (adversarial inputs, planted faults). Head `bcde61be518c83edd5351708e041fe6d34e3d3c7`, fix round `2b4ea41..bcde61b`, base `616cf2d`.

No blocker. 2 should findings. Both are new defects of the fix commit (rule d of RULES-18.md).
All earlier findings are closed. No send without a confirm dialog was found. No wrong source, destination or fee was found.
"Probe" is a test of mine against the author's mock node. Node behaviour is read in the ycash6 source, `upgrade/pqready` `0f32cd2`. It was not run.

## Findings

### 1. should: with small coins in the address, the Max dialog can show far less than the node moves
`src/pqspend.cpp:34`, `:39`, `:143-146`

- The wallet counts the first 50 other coins of `listunspent`, small ones too, and shows their sum.
- ycash6 skips a coin worth no more than the fee of its own input (`rpcwallet.cpp:8719`) BEFORE it counts to 50 (`:8727`, `:8741`). So other, larger coins take the place of the skipped ones.
- Input: `rqf...` with 50 coins of 0.00001 YEC, listed first, and 50 coins of 100 YEC. Max.
- Result (probe; the mock answers as the node's code selects): the dialog says "0.0005 YEC", "50 coins of this address", "you are asked again for the rest (5000 YEC)". That one call moves all 5000 YEC. The status bar then says "(5000 YEC moved)". No second dialog comes.
- The user confirms 0.0005 and 5000 leave. The second read does not help: it has the same sum.
- The same holds for the second step of Shield.
- It can be reached from outside. The order is that of the txid. The relay limit for such an output is far below the skip limit, by the node's code: 3 x the relay rate for its size (`policy.cpp`, `GetPQDustThreshold`) against at least 5,000 zat/KB (`PQInputMarginalFee`, `DEFAULT_ATTESTED_FEE_FLOOR_PER_KB`). The skip limit grows when the attested price falls. One cheap transaction with 50 small outputs, or small pool payouts, is enough.
- Deviation 4 of the fix report names the other direction only ("the dialog can be too high by their value").
- The limit of 50 came with this fix. At `2b4ea41` the dialog showed the sum of all coins, which is right here but for the small coins.
- Fix: the wallet does not know the skip limit, so the amount must not be too low. With more than 50 other coins, show the largest sum that one call can take (the 50 largest) as "up to", and say that the node chooses. Or say in the dialog that up to the whole sum may go. Add a test with small coins first.

### 2. should: a confirmed Max or Shield is dropped without a word when the user starts another send
`src/sendtab.cpp:764`, `:788`, `:748`, `:797`

- `run->click` becomes 0 only in `callStep`. Between the user's OK and the second balance answer the run still counts as "a click whose balance is being read". Any new send, Max or Shield raises `sendClicks`, and the confirmed run ends silently.
- Input A: two rows, `rqf...` 5 YEC and `rqs...` 7 YEC. Shield the first and confirm. Shield the second while the node still answers `listunspent`. Result (probe, answer after 300 ms and after 1500 ms): 2 dialogs confirmed, 1 call, for `rqs...` only. No error, no message.
- Input B: Max from `rqf...`, confirmed. Then an ordinary send from an s-address. Result (probe): only `z_sendmany` is called. The Max is gone, no message.
- With an answer in 0 ms both calls are made. A node that holds its lock (block connect, a large wallet) answers late, and nothing on the screen says that the first one is still waiting.
- No coins are lost. But the user confirmed a send, sees "Tx submitted" (of the other one), and believes that both went.
- At `2b4ea41` the call followed the dialog at once, so this could not happen.
- Fix: a new click may replace a run only before its dialog was confirmed (test `confirmed.isEmpty()` too), or say that the confirmed send was not made. Add a test with a late answer.
- Same cause, smaller: what the user types into the form during that wait is wiped when the late call is made (`:795`, probe: the new recipient and amount are gone).

## Earlier findings

Evidence "test" is the author's test in `tests/pqspend_test.cpp`, which I read and ran.

| Finding | State | Evidence |
|---|---|---|
| A1 null fee refused by ycash-dd | closed by the lead's decision | null is sent; recorded under Deviations; `refusedByTheNode` |
| A2 the Max refusal names a closed way | closed | `maxRefusals`; probe with rewards only at step 0: "Shield them from the Balance tab." and no call |
| A3, B2 coins counted that the node leaves | closed for the given inputs | `unconfirmedCoins`; own change is told by `fee`, which ycash6 gives for the wallet's own only. The new limit of 50 has its own defect: finding 1 |
| A4 rules without a test (8 faults) | closed | `rowActions`, `forgottenWithTheConnection`, `balanceRow`, `noStepAfterAFailedOne`, `formIsClearedOnce`, `saplingClosed` |
| A5 rewards smaller than the fee stop Shield | closed | `rewardsBelowTheirFee`; the text matches ycash6 `ShieldPQCoinbase` |
| A6 a number in the fee field | closed | `feeFieldAfterAnEmptyList` |
| A7 a comment lost its function | closed | read |
| B1 second step with an old amount | closed | `secondStepReadsTheBalance`; probe with all answers 700 ms late: 6.25, then 5 |
| B3 rules without a test | closed | `maxAmounts`, `feeOfTheTransactionSent`, `feeField`, `forgottenWithTheConnection`, `formIsClearedOnce`, `balanceRow` |
| B4 repeat as "0 YEC" | closed | `repeatWithoutAValue` |
| B5 answer without an operation id | closed | `answerWithoutAnOperation` |
| B6 an old step 0 is kept | closed | `stepNoLongerAnswered` |
| B7 Shield does nothing without a word | closed | `rowWithoutSpendableCoins` |
| B8 a late fee reply | closed | `feeOfTheTransactionSent` |
| B9 Max moves to another address | closed | `maxOfAnAddressThatIsGone` |
| B10 `(int)` without a range check | closed | `replies`, `stepNoLongerAnswered` |

## What was tried (probes)

| Input | Result |
|---|---|
| every answer 700 ms late, Shield of rewards and other coins | no dialog before the balance; 2 dialogs, 2 calls, right amounts |
| every answer sent twice on the wire | 2 dialogs, 2 calls, none doubled |
| remaining coins forever, the balance never changes, 4 confirms then cancel (Max, Shield) | 4 calls, 5 dialogs, one dialog before each call, then stop |
| the balance falls from 7 to 2 under the dialog | not sent; a new dialog with 2, then one call |
| the server is gone after the confirm | "The balance of the address could not be read, so this step was not sent"; no call |
| `listunspent` answers null, an object, text, odd rows | one error, no dialog, no call |
| cancel of Send, Max and Shield | no call, no error, the form is kept |
| recipient and source changed after a confirmed Max | the call has the confirmed source and recipient; the new form is wiped (finding 2) |
| an ordinary send between the two Shield steps | step 2 is still asked, with its own dialog |
| Max with a memo to Sapling, then to an s-address | the memo is in the dialog; for the s-address in neither dialog nor call |
| rewards only: step 0, step 1, closed | step 0: Shield only, with the reason. Step 1: Send and Shield. Closed: Send only |
| no-deposit height reached, auto-shield on | no Shield on any row; no Sapling output in a send or Max |
| 0.00000001, 21000000, 20999999.99999999 | the same text in the field, the dialog and the call |
| nine decimals `1.123456789` | the field takes 1.12345678; the same in the dialog and the call |
| `1,5`, `1e5`, `-3` | the field drops the character: 15, 15, 3. The dialog and the call show that number (follow-up 1) |
| 0 | sent as "0" after a dialog, as at the base. An empty amount is refused |
| Max of 0.00000001; of 20999999.99999999 + 0.00000001; of 0.1 + 0.2 | right in the field and the dialog |

## Planted faults: 16, one at a time, whole `pqspend_test` each

They were in a copy of the tree, each behind an environment variable. With none on: 45 passed, 0 failed, 1 skipped.

| # | Fault | Result |
|---|---|---|
| 1 | after the dialog a smaller amount is sent without a new confirm | **survives** |
| 2 | a replaced click still shows its read error | **survives** |
| 3 | a run that has made a call can still be replaced by a new click | **survives** |
| 4 | the balance is used after the first `gettransaction` answer, not the last | caught: the test crashes after `clickedTwice` |
| 5 | unconfirmed coins of others use up places of the 50 | **survives** |
| 6 | "Insufficient coinbase funds" lets a Max go on too | **survives** (the node never says it for a Max) |
| 7 | any refusal with the word "coinbase" lets the next step follow | **survives** |
| 8 | Max stays ticked when the list jumps from an s-address to a post-quantum one | **survives** |
| 9 | a repeat takes the last confirm for its own | caught: `maxStopsWhenCancelled`, `formIsClearedOnce` |
| 10 | no word when a confirmed step has nothing left and a step follows | **survives** |
| 11 | the old balance tooltip is shown for Max and Shield | **survives** |
| 12 | own unconfirmed change is never looked up | caught: `unconfirmedCoins` |
| 13 | rewards that stay are not named in the note | caught: `max` |
| 14 | the status bar shows the wallet's amount as moved | caught: `unconfirmedCoins` |
| 15 | the amount is kept when Max is unticked because the source is gone | caught: `maxOfAnAddressThatIsGone` |
| 16 | Max to several recipients is not refused | caught: `maxRefusals` |

7 caught, 9 survive. The code is right in all 9. My probes catch 1 and 3.

## Follow-ups (they do not block)

1. `src/sendtab.cpp:15`: a decimal comma is dropped while typing, so `1,5` becomes 15. The dialog shows 15. Old behaviour of the base, for every address type.
2. `src/sendtab.cpp:753`: Shield does not look at the no-deposit height between its steps. Probe: the height comes while step 1 computes, the wallet knows it, and step 2 still offers and calls a merge to Sapling. By its code the node refuses it (`SaplingNoDepositRefusal`), so no coins move.
3. `src/sendtab.cpp:771-779`: after "you are asked again for the rest" the wallet says nothing when the node reports remaining coins but the balance has none (probe: 1 dialog, no message).
4. Test gap, `src/sendtab.cpp:780`: fault 1. This is the most important one: the tests change the amount upwards or to nothing, never to a smaller amount.
5. Test gap, `src/sendtab.cpp:797`: fault 3. A send between two Shield steps.
6. Test gap, `src/sendtab.cpp:788`: fault 2.
7. Test gap, `src/pqspend.cpp:28`: fault 5.
8. Test gap, `src/pqspend.cpp:134`: faults 6 and 7.
9. Test gap, `src/sendtab.cpp:168`: fault 8.
10. Test gap, `src/sendtab.cpp:773`: fault 10.
11. Test gap, `src/sendtab.cpp:705`: fault 11.

## What ran

- `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release` with ccache, all targets, `yecwallet` too. GCC, Ubuntu's apt Qt 6. CI uses Qt 6.5.
- `ctest -j3` on the unchanged head: 7 of 7 suites pass. In all 294 passed, 0 failed, 8 skipped.
- By suite, passed/skipped: yellowback 128/4, nodecompat 12/1, nodedatacheck 16/1, connection 8/0, featuregate 38/0, hideinactive 47/1, pqspend 45/1 (`realNode`).
- `tests/check-rpc-contract.py`: matches, rpcversion 15.
- 21 probe functions of mine. 4 fail on the head: the two of finding 2, the one of finding 1, and that of follow-up 2. One more, an empty amount, first had a wrong expectation of mine: the wallet refuses it, which is right.
- 17 runs of `pqspend_test` for the faults (one with none on).

## Not verified

- No real node was run. The selection in finding 1 is read from ycash6's code; the mock only answers with the sum that this code gives.
- ycash-dd and kogany were not read.
- The author's 48 faults were not planted again.
- Qt 6.5, macOS, Windows and the repository's CI.
