CHANGES NEEDED

Re-reader C, node RPC contract and the earlier findings. Branch `b7/pq-spend`, head `bcde61be518c83edd5351708e041fe6d34e3d3c7`, fix round `2b4ea41..bcde61be5`.
Node: ycash6 `upgrade/pqready`, files read over https on 2026-12-25. The commit id was not available to me. Line numbers are of that copy.

All 17 findings of A and B are closed, A1 by the lead's decision. Every call is right against ycash6.
One new defect of the fix commit blocks: with more than 50 coins the Max and Shield dialog can show far less than the node then sends (verdict rule b and d).

## Findings

### 1. should, blocks: with more than 50 coins the dialog can show 0.01 YEC while the node moves 1000

- `src/pqspend.cpp:34` (`otherNext`), `:45`, `:144-145`; used at `src/sendtab.cpp:767`.
- The wallet adds up the first 50 non-reward coins of `listunspent`.
- The node first skips each post-quantum coin worth no more than the fee of its own input (`rpcwallet.cpp:8719`, `continue`). Only then does it count to 50 (`utxoCounter++`, below that test). So the node's 50 are the first 50 coins **that pay for themselves**.
- Each skipped coin among the wallet's first 50 is replaced by a later coin that the dialog did not count.
- Input: 50 coins of 0.0002 YEC that sort first, then 10 coins of 100 YEC. The address is SLH-DSA, where the limit is 0.00027 YEC without an attested price. Choose Max.
- Probe in the wallet's window (the mock answers as the node's code would): the dialog says "0.01 YEC", "50 coins of this address", "you are asked again for the rest (1000 YEC)". One confirm. The status bar then says "(1000 YEC moved)". No second dialog comes, because `remainingUTXOs` is 0.
- The second read does not help. It computes the same wrong sum.
- The user confirmed 0.01 YEC and was promised a second question. A user who wants a small first transfer sends everything.
- It can be reached from outside. The node's own comment on `PQInputMarginalFee` says that outsiders can place such outputs on a known address at the relay dust price. The order is that of the txid, which a sender can grind.
- It can also happen without an attacker. With an attested price the rate is $0.02 per KB. My estimate of the limit at $0.05 per YEC: about 3 YEC for an SLH-DSA coin and 0.6 YEC for an FN-DSA coin.
- The recipient is the right one. That is why this is not called a blocker.
- New in this commit. Before it, the dialog showed the sum of all coins, which is never too low. Deviation 4 of the author names only the case where the dialog is too **high**.
- The second Shield step uses the same sum. The rewards step does not have the fault: `ShieldPQCoinbase` skips no small coin, and takes the largest first as the wallet does.
- Fix: never show less than the node can take. With more than 50 other coins, show the sum of the 50 largest as "at most", or the sum of all. Do not promise another question. Add a test with small coins first.

## The confirmation dialogs: is the amount the one that is sent?

| Dialog | Amount | Judgement |
|---|---|---|
| Send, typed amount | the string sent to `z_sendmany` | right |
| Max, up to 50 coins | read before the dialog and again after it | right, less the coins too small to pay for themselves. The note says so |
| Max, more than 50 coins | the first 50 of `listunspent` | **wrong when small coins are among them** (finding 1) |
| Shield, rewards | the 50 largest | right |
| Shield, second step | read again after step 1 (`secondStepReadsTheBalance`, 105 and not 5) | right up to 50 coins; else finding 1 |
| Repeat for the rest | read again, not taken from the answer | the same |
| The amount changes under the dialog | no call, new dialog that names the old amount | right |

The amount is before the fee. The note says "less the fee set by the node".

## Earlier findings

Tests are in `tests/pqspend_test.cpp`, all passing in my run.

| Finding | State | Evidence |
|---|---|---|
| A1 null fee on ycash-dd | closed by the lead's decision | The node's words are shown alone, as plain text. No later step, nothing watched, a new try works. `errorText` `src/zcashdrpc.cpp:94`; `refusedByTheNode` 502 for Send, Max, Shield |
| A2 the refusal names a closed way | closed | `refusal` uses `actions`; four cases in `maxRefusals` 451 |
| A3 unconfirmed coins counted | closed | `src/pqspend.cpp:27`. The rule fits the node: `gettransaction` gives `fee` only when `IsFromMe` and all inputs are known, close to `IsTrusted`. `unconfirmedCoins` 650 |
| A4 eight rules without a test | closed | faults 11, 14 to 20: `rowActions` 945, `forgottenWithTheConnection` 779, `balanceRow` 893 (15 and 16), `noStepAfterAFailedOne` 531, `formIsClearedOnce` 801 (18 and 19), `saplingClosed` 1008. Tests read, faults not planted again |
| A5 small rewards stop Shield | closed | `leavesNextStep` matches the node's text "Insufficient coinbase funds"; `rewardsBelowTheirFee` 546 |
| A6 number in the fee field | closed | `feeFieldAfterAnEmptyList` 857 |
| A7 comment | closed | stands above `getDefaultSaplingAddress` again |
| B1 old amount in the second step | closed | `askStep` reads before and after each dialog; `secondStepReadsTheBalance` 560, `amountChangesUnderTheDialog` 578 |
| B2 coins that stay, and nothing says so | closed | The note names both kinds. The status bar shows `mergingTransparentValue` or `shieldingValue`. The case above 50 coins is new: finding 1 |
| B3 rules without a test | closed | `noStepAfterAFailedOne` 531, `maxAmounts` 739, `feeOfTheTransactionSent` 721, `forgottenWithTheConnection` 779, `formIsClearedOnce` 801, `feeField` 826, `balanceRow` 893 |
| B4 repeat as "0 YEC" | closed | `repeatWithoutAValue` 693 |
| B5 no operation id | closed | `src/controller.cpp:910`; `answerWithoutAnOperation` 704 |
| B6 old step 0 kept | closed | `stepNoLongerAnswered` 956 |
| B7 Shield without a word | closed | `rowWithoutSpendableCoins` 979 |
| B8 late fee reply | closed | `feeOfTheTransactionSent` 721 |
| B9 Max jumps to another address | closed | `maxOfAnAddressThatIsGone` 763 |
| B10 `(int)` without a range | closed | `src/pqspend.cpp` `restOf`, `src/zcashdrpc.cpp:425`; `replies` 299 |

## Calls against ycash6

| Call | Sent | Node | Result |
|---|---|---|---|
| `z_sendmany` | from, recipients, 1, null | minconf 3rd; fee 4th, `isNull` tested; answers a string | right |
| `z_mergetoaddress` | [from], to, null | fee 3rd, null tested; default limit 50; coinbase left out | right |
| `z_mergetoaddress`, memo | [from], to, null, null, null, hex | 4th and 5th null tested; memo 6th; refused to a post-quantum recipient, where the wallet sends none | right |
| `z_shieldcoinbase` | from, sapling, null | from is a string; fee 3rd, null tested; default limit 50; memo is 5th and not sent | right |
| `gettransaction` | txid | `fee` numeric, zero or negative, absent when not from this wallet or an input is unknown | right |
| `listunspent` | 0 | `txid`, `address`, `amount`, `generated`, `confirmations`, `spendable`; same `mapWallet` order as the merge | right |

- Answer fields read: `opid`, `remainingUTXOs`, `mergingTransparentValue`, `shieldingValue`. The names equal the node's (`rpcwallet.cpp:9000-9008` for the merge, the end of `ShieldPQCoinbase` for the rewards).
- `COINS_PER_CALL` 50 equals both defaults. `MAX_PQ_INPUTS_PER_TX` is 100 and does not cut in.

## Planted faults: 12 planted, 4 caught, 1 caught now and then, 7 survive

Compiled into a copy, switched on one at a time by an environment variable, each run against the whole `pqspend_test`. With none on: 47 passed (45 and my 2 probes), 0 failed, 1 skipped.

| # | Fault | Result |
|---|---|---|
| 1 | the rewards dialog shows all rewards, not the 50 largest | caught: `moreCoinsThanOneCallTakes` |
| 2 | unconfirmed coins of others use up places of the 50 | survives |
| 3 | the limit is 49 | caught: `moreCoinsThanOneCallTakes` |
| 4 | what a Shield moved is read from `remainingValue` | caught: `replies` |
| 5 | "Insufficient coinbase funds" continues after any call, not only the rewards step | survives |
| 6 | a new click drops the rest of a Max or Shield that is already under way | survives |
| 7 | an error "no coins" at the end of a Shield that worked | caught: `amountChangesUnderTheDialog(Shield)` |
| 8 | Max is unticked for ordinary addresses too when the source is gone | survives |
| 9 | a coin without `confirmations` counts as unconfirmed | survives |
| 10 | the balance is used after the first of several `gettransaction` answers | caught in 7 of 12 further runs of `unconfirmedCoins`; passed the full run |
| 11 | step 2 is read as "not known" | survives |
| 12 | the balance tooltip is shown for Max and Shield | survives |

## Follow-ups

These do not block.

1. `src/pqspend.cpp:28`: no test that unconfirmed coins stay out of the 50 (fault 2).
2. `src/sendtab.cpp:797`: no test for a click during a running Max or Shield (fault 6).
3. `src/zcashdrpc.cpp:135`: the test depends on the order of the replies (fault 10). Use several unconfirmed transactions, with own change answered last.
4. `src/pqspend.cpp:134` (fault 5), `src/sendtab.cpp:168` (fault 8), `src/pqspend.cpp:27` (fault 9), `src/zcashdrpc.cpp:425` (fault 11), `src/sendtab.cpp:705` (fault 12): no test.
5. nit, `src/zcashdrpc.cpp:134`: on a node with `-spendzeroconfchange=0`, own unconfirmed change is not trusted (`CWalletTx::IsTrusted`) and stays, but the dialog counts it. By reading.
6. nit, `src/zcashdrpc.cpp:409`: when `gettransaction` fails for own change, that change counts as someone else's. The dialog is then too low by it. By reading.
7. nit, `src/connection.cpp:1003`: while the wallet's own import rescans, `doRPCSafe` drops calls without an answer. Send with Max then does nothing and says nothing. The dropping is old. By reading.

## What ran

- `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release` with ccache, all targets, `yecwallet` included: 319 of 319 steps, no error. GCC, Qt 6.4.2 from apt.
- `ctest -j4` on the unchanged head: 7 of 7 suites pass, 0 fail. All suites together: 294 passed, 0 failed, 8 skipped.
- `pqspend_test`: 45 passed, 0 failed, 1 skipped (`realNode`). `yellowback_test`: 128 passed, 0 failed, 4 skipped.
- `tests/check-rpc-contract.py`: matches, rpcversion 15. The contract copy equals ycash6's.
- 2 probes: finding 1, and a Shield of rewards alone (one dialog, no error, "6.25 YEC moved").

## Not verified

- No real node was run. In finding 1 the node's part is from its source, and the mock's answer was set by hand to match it.
- The dollar estimate in finding 1 is computed from the node's rate and input sizes, not observed.
- CI uses Qt 6.5.3; this was 6.4.2. macOS, Windows and the repository's CI were not run.
- kogany and ycash-dd were not read. The author's 48 faults were not planted again.
