# CHANGES NEEDED c269afde5856ae5de27a649f9f800ccfac8bbb34

Reviewer C. Subject: `b7/multisig-screens`, `git diff 1e716ea96..HEAD` (six commits), and the feature against `upgrade/pqready`
(merge base 616cf2d94, no commits behind, merges clean).

No blocker. I found no way to sign or send a payment other than the one the node decoded from the same text.
F1 to F16 are closed as they were reported. The fix of F7 breaks one ordinary payment (finding 1).
Finding 2 is older than these six commits, and no earlier review named it.

## Findings

1. **should: a payment to the shared address itself is always refused. New with the fix of F7.**
   `src/multisig.cpp:438` and `:449`, used at `src/multisigtab.cpp:788`.
   `fitsNewTx()` adds up every output marked `ismultisigchange` and wants that sum to be `change` of `pqmultisig_newtx`.
   A recipient that is the shared address is marked as change as well. The container has no change mark: after the
   transaction come only the policy, the coin amounts, the signatures and a checksum (I took the `unsigned` fixture apart).
   So `decode` can only go by the address. The wallet reads it the same way (`src/multisigtab.cpp:1066`, "Everything goes back to the shared address").
   - Input: pay 0.3 to the shared address. Outputs 0.3 and 0.69966485, both to it and both marked. `newtx` says `change` 0.69966485. The sum is 0.99966485.
   - Input: pay 1 to it, fee from the amount. One output of 0.99966485, marked. `newtx` says `change` 0.
   - Result, both run: "The node says two different things about the fee, the change, the coins or the expiry of this
     payment. It was discarded". With the `fitsNewTx` check taken out, both are accepted, so the check is the cause.
   - Why it matters: the wallet's own text for `too-many-inputs` (`src/multisig.cpp:514`) tells the user to do this:
     "First pay a part to the shared address itself". An account with many small coins then has no way out in the wallet.
   - Fix: compare `change` with the output that is left after the recipients are taken out (`rest` at `src/multisigtab.cpp:786`), 0 without one.
     Add both inputs as tests. No test pays the shared address today.
   - This rests on my reading of `change` and `ismultisigchange`. The specification is not in this repository. See contract point 5.
2. **should: the end of a send can be lost without a word. Not new.** `src/multisigtab.cpp:892` and `:193`.
   - Input: a saved payment with enough signatures, "Send", then "Close" before the node answers. "Close" stays on during the call.
     No question is asked, the answer is dropped, and both status lines are empty. The node may have sent it.
   - Input: the same, but the connection is made anew instead of "Close". The status is empty and "Send" is on again.
   - A call that times out does say "It is not known whether the payment was sent" (`:1091`). These two paths do not.
     Sending the same file again is harmless. A user who thinks nothing was sent and makes a new payment pays twice.
   - Fix: keep "Close" off while `pqmultisig_finalize` runs, or ask. Say the text of `:1091` when `restart()` drops a send.
3. **nit: the watch-only text claims more than the node said.** `src/multisigtab.cpp:640`. After an import on a locked wallet it says "this
   wallet holds none of its keys and cannot sign". The node did not search then (contract point 4). Say "none of its keys was found", as the text before the import does.
4. **nit: only 5 recipients are in sight.** `src/multisigspend.ui:75`. With 14 outputs at 1000 x 700, 5 rows are visible and "Sign" is on.
   The total and the number of recipients are shown. Reviewer A named this inside F5. The fix report does not answer it.
5. **nit: a 200 answer whose whole body is `null` now goes to the error handler** (`src/connection.cpp:977`). That is right. But the older
   `doRPCWithDefaultErrorHandling` (`:1040`) indexes the text "Unknown error" and by reading throws, where `null` passed quietly before. No JSON-RPC node sends
   such a body. The report names the older fault. Guard `:1040` with `parsed.is_object()` some day.

## F1 to F16

"Fault" is the number in the next table.

| Finding | State | Evidence |
|---|---|---|
| F1 account changes silently | closed | `payFrom` is kept apart from the box; index -1 when it is not in the list. Fault 1 |
| F2 payment gone during the dialog | closed | The text is copied before the dialog and compared after it; the same for the account file. Faults 2, 3 |
| F3 crash on nested lists | closed | Depth above 2 is refused before parsing. 10 further texts of mine (closing brackets first, BOM, NUL, broken text, two objects, brackets after a good record) all refused, no crash. Faults 4, 5 |
| F4 unsaved signatures lost | closed | The payment stays, can be saved, and Sign and Send are off. Faults 6 to 9 |
| F5 amounts out of sight | closed | The amount stands before the address; measured by `reviewIsReadable` at 700. Rows below the fifth: finding 4. Fault 10 |
| F6 bad file first blocks good ones | closed | Left out and named, the rest is opened, any order. Faults 11 to 13 |
| F7 expiry, fee, inputs, change not compared | closed as reported, with a regression | Every field is compared, expiry 0, past and too late are refused. It refuses too much: finding 1. Faults 14 to 20 |
| F8 no end of a rescan | closed | One end for each start, also on an error, a new connection and a call that fails at once. Faults 21 to 23 |
| F9 any getkey answer counts | closed | The address is compared; only -4, -5, -8 mean "not held". Faults 24 to 28 |
| F10 more than 8 decimals | closed | 2,100,000 amounts (1,500,000 random, the 300,000 lowest and highest) read back exact, none refused. Above about 16,777,216 YEC a ninth decimal can vanish in the double itself (20999999.999999999 is read as 21000000); the error is below one zatoshi. Fault 29 |
| F11 field twice | closed | Counted while parsing, escaped names too. Fault 30 |
| F12 copy counts as saved | closed | `unsaved` stays. Fault 31 |
| F13 list loses a row | closed | Earlier rows stay, newer ones win. Faults 32, 33 |
| F14 coin twice, txid, recipient | closed | All refused before the payment is shown. Faults 34 to 38 |
| F15 `added` cut to 32 bits | closed | Range check. Fault 39 |
| F16 both handlers called | closed | One handler, once. Rest: finding 5. Faults 40, 41 |

## Planted faults

44 faults, one at a time, each against the whole `multisig_test`. All 44 were caught. The first failing test is named, with its line in `tests/multisig_test.cpp`.

| # | Fault | Caught by |
|---|---|---|
| 1 | F1: the choice follows the list | `chosenAccountGoes`, 1746 |
| 2 | F2: no comparison after the payment dialog | `paymentGoesWhileSaving`, 997 |
| 3 | F2: no comparison after the account file dialog | `createConnectionChangesInTheDialog`, 677 |
| 4 | F3: no limit of the nesting | SIGSEGV of the test program |
| 5 | F3: a backslash in a text is not skipped | `accountFileRefused(brackets in a text)`, 317, then SIGSEGV |
| 6 | F4: an answer that does not fit closes the payment | `amountsNotChecked`, 937 |
| 7 | F4: not blocked while the node is asked again | `recheckFindsAnother`, 954 |
| 8 | F4: Sign ignores the block | `recheckFindsAnother`, 954; `newConnectionNotChecked`, 1629 |
| 9 | F4: Send ignores the block | `recheckKeepsUnsavedSignatures`, 977 |
| 10 | F5: the amount after the address | `reviewIsReadable`, 1351 |
| 11 | F6: a bad first file is taken | `invalidSignatureInAnyOrder`, 1460 |
| 12 | F6: the good file is blamed | `fewerThanK`, 1444 |
| 13 | F6: the rest is not opened after a bad first file | `invalidSignatureInAnyOrder`, 1460 |
| 14 | F7: expiry 0 taken | `newPaymentExpiry(never)`, 871 |
| 15 | F7: past expiry taken | `newPaymentExpiry(past)`, 871 |
| 16 | F7: later than asked taken | `newPaymentExpiry(30 days)`, 871 |
| 17 | F7: limit one block too high | `newPaymentExpiry(one block later)`, 871 |
| 18 | F7: change not compared | `newPaymentSaysTwoThings(change)`, 821 |
| 19 | F7: coins not compared | `newPaymentSaysTwoThings(inputs)`, 821 |
| 20 | F7: nothing of the newtx answer compared | `newPaymentSaysTwoThings(fee)`, 821 |
| 21 | F8: no end at a new connection | `joinWithRescan`, 657 |
| 22 | F8: a start although the call failed at once | `joinWithRescan`, 667 |
| 23 | F8: no end after an error | `joinWithRescan`, 648 |
| 24 | F9: any answer is "this wallet", when making | `getkeyAnswersAnother`, 601 |
| 25 | F9: any answer is "this wallet", when joining | `getkeyAnswersAnother`, 597 |
| 26 | F9: -32603 counts as not held | `joinHolderNotKnown(-32603)`, 582 |
| 27 | F9: -4 does not count as not held | `joinHolderNotKnown`, 572 |
| 28 | F9: k and n of the import answer not compared | `importAnswersAnother(k)`, 627 |
| 29 | F10: more decimals are rounded | `amounts`, 250 |
| 30 | F11: a field twice is taken | `accountFileRefused(k twice)`, 317 |
| 31 | F12: a copy counts as saved | `pasteAndCopy`, 1534 |
| 32 | F13: earlier rows are lost | `listFails`, 1682; `listWithAnOddRow`, 1703 |
| 33 | F13: the newer row is ignored | `listWithAnOddRow`, 1704 |
| 34 | F14: the same coin twice | `oddDescription(the same coin twice)`, 1278 |
| 35 | F14: txid that is no hash | `oddDescription(txid too short)`, 1278 |
| 36 | F14: recipient not checked | `oddDescription(recipient is no address)`, 1278 |
| 37 | F14: post-quantum recipient of another network | `oddDescription(recipient of another network)`, 1278 |
| 38 | F14: transparent recipient of another network | `oddDescription(transparent, another network)`, 1278 |
| 39 | F15: `added` cut to 32 bits | `signAnswerIsOdd(4294967297)`, 1140 |
| 40 | F16: no `return` | `overHttp`, unhandled exception |
| 41 | F16: only broken JSON is refused | `overHttp`, unhandled exception |
| 42 | Core: `amounts` not looked at | `amountsNotChecked`, 916 |
| 43 | Core: the signed file is not compared | `signedFileIsAnother`, 1110 |
| 44 | Core: the unsigned text is kept after signing | `coSign`, 905 |

## What is shown is what is signed

- `current` holds one text and its description. They are replaced together (`take()`), only after a decode of that very text.
- `sign()` sends that text. The new text is decoded and must have the same address, coins, amounts, outputs, change marks, fee, expiry and branch, and exactly the counted new signatures.
- An opened file is decoded from the text that is kept. Combined text is decoded again before it is taken.
- A new connection blocks Sign and Send until the node describes the text as before. Opening a further file lifts the block too, but only after a new decode that fits what is shown.
- After the send question the state is checked again.

## The contract points left to the node

| Point | Judgement |
|---|---|
| 1 `mykeys` is a list of addresses | Fits its sibling `keys`. Safe if wrong: a number hides every account and refuses every import, with a message. Nothing works then, so the node has to confirm it before the hook. |
| 2 `network` is main, test, regtest; `branchid` is text | Fits the account file. Safe if wrong: no payment can be opened. Confirm. |
| 3 getkey: -4, -5, -8 mean "not held" | Acceptable. -4 is also the general wallet error, so a fault can read as "another co-signer". Only a label and the button text depend on it; `mykeys` of the import decides. Better: the node uses the named error `pqmultisig-no-key`, which the wallet already knows. |
| 4 import on a locked wallet has no field for "did not search" | Not good enough for users. A holder of a key can be told that the wallet holds none (finding 3). The node should state it in a field; until then the wallet should not say it as a fact. |
| 5 (the extra one) `change` of newtx is an amount, 0 without change | Safe if wrong, but every payment without change is refused. The node must also say what `change` and `ismultisigchange` are when a recipient is the shared address itself. The wallet's present reading fails there (finding 1). |

## What ran

- Ubuntu 24.04, Qt 6.4.2 from apt, `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release` as in `yecwallet-tests.yml`, without ccache. All targets build, the wallet too.
- `ctest`: 7 of 7 programs pass. `multisig_test`: 307 passed, 0 failed, in Release and without a build type.
- The 44 faults ran without a build type.
- `tests/check-rpc-contract.py` and `check-version.sh --warn`: pass.
- Probes of my own, not kept: payment to itself (2 inputs), Close and a new connection during a send, 14 outputs, a blocked payment and a further file, the hostile account files, the amounts.
- Against `upgrade/pqready`: outside its own files the feature changes only `CMakeLists.txt` and the one condition in `src/connection.cpp`. No regression found in the older test programs.

## Not verified

- No real node. Every answer is a fixture written from the contract. That the node signs only what it decodes is the node's part.
- The specification itself: it is not in this repository. I judged by the code, the documents and the fixtures.
- The hook in the main window, which does not exist yet.
- Qt 6.5.3 of the CI, Windows, macOS, the static release build, native file dialogs.
- `-D_GLIBCXX_ASSERTIONS` was not repeated.
- The author's 83 faults were not repeated; the 44 above are my own selection.
- The exception of finding 5 was read, not run.
