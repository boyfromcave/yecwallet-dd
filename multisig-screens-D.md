CHANGES NEEDED

Reviewer D, adversarial inputs and planted faults. Branch `b7/multisig-screens`, head `c269afde5856ae5de27a649f9f800ccfac8bbb34`.

No blocker. Five "should" findings. I found no way to get a signature for something other than what the screen shows.

## Findings

### 1. should: a payment to the shared address itself is refused when the node marks change by address
- `src/multisig.cpp:438` (`fitsNewTx`), used at `src/multisigtab.cpp:788`. New in 246673a / 00a6bc3.
- Input: the shared address pays 0.3 to itself. The decode marks both outputs `ismultisigchange: true`. `newtx` says `change: 0.69966485`, the real change.
- Result (run): "The node says two different things about the fee, the change, the coins or the expiry of this payment. It was discarded, and nothing is signed."
- Why: `fitsNewTx` adds up every output marked as change (0.99966485) and compares that with `change`.
- The payment file holds no change mark. I took the container of `newtx.json` apart: after the transaction come the policy, one amount per input, the signature count and a SHA-256. So a decode can only tell change by its address.
- The wallet itself advises this payment, for `too-many-inputs` (`src/multisig.cpp:514`): "First pay a part to the shared address itself". With such a node, coins in many small pieces cannot be moved from this screen.
- With only the second output marked, the payment is accepted (run). No test pays the shared address itself. No node was available, so which of the two a node answers is not known.
- Fix: leave out the outputs that match a payee, and compare `change` with the rest. Add both cases as a test.

### 2. should: the outcome of a send is lost without a word
- `src/multisigtab.cpp:892` (`closePayment`), `:981` (Close stays on while busy), `:149` and `:193` (`onConnected`, `restart`).
- Input a (run): press "Send", then "Close" before the answer. No question, no text. The payment is gone from the screen and "new payment" is on. The answer with the txid is dropped.
- Input b (run): the connection breaks during the send. The screen says "It is not known whether the payment was sent". Then `onConnected` runs and clears that text. After the recheck "Send" is on, with "There are enough signatures. One co-signer sends the payment."
- Why: the user is led to believe that nothing was sent, and can make the same payment again from other coins. Sending the same file twice is harmless; a new payment pays twice.
- Fix: remember on `Current` that a send was started. Keep the warning until the outcome is known. Ask before closing then.

### 3. should: "this wallet" for a key that the connected node does not hold
- `src/multisigtab.cpp:510` (`askHolder`), `:145` (`onConnected`).
- Input (run): add an address. Connect to another node before `pqmultisig_getkey` answers. The old answer arrives. The row says "this wallet". The new node is never asked: one `getkey` call in all.
- `askHolder` is the only call without the generation check of `run()`. A finished answer also stays: `onConnected` keeps `seats` with their holders.
- Why: the user makes an address in the belief that one of its keys is in this wallet. The later warning comes only when `mykeys` is empty (`:562`), not when just this key is missing.
- Fix: drop old answers. On a new connection set each holder to "not checked yet" and ask again.

### 4. should: a 200 answer that is no JSON object still ends the wallet through the default error handler
- `src/connection.cpp:978` with `src/connection.cpp:1040`.
- `ne(reply, "Unknown error")` passes a JSON string. `doRPCWithDefaultErrorHandling` then does `parsed["error"]` on it. A small program with the bundled parser shows it: `type_error.305, cannot use operator[] with a string argument with string`. Nothing catches it in the slot. I did not run the whole wallet into it.
- The author names this and leaves it. For `<html>` and `[1]` the wallet ended before too. For the body `null` it is new: the old code called `cb(null)`, the new code goes to the handler that throws.
- It does not touch the shared-address client, which reads errors with `field()`.
- Fix: pass `json::object()` or a discarded value, or test `parsed.is_object()` in the handler. One line.

### 5. should: rules that no test defends
Each was removed, and all 307 tests still passed.
- a. `src/multisig.cpp:397`: `need` equals `k`. Without it the page can say "1 needed" for a 2 of 3.
- b. `src/multisigtab.cpp:185`: a late **error** of a closed payment or an old connection is dropped. Only the late good answer is tested.
- c. `src/multisigtab.cpp:63` and `:64`: the send question is plain text, and Cancel is its default button. The tests replace `confirmFn`, so the real one never runs.
- d. `src/multisigtab.cpp:1071`: "and N more, listed on the page". Without it the question before sending hides recipients 13 and up.
- e. `src/multisigtab.cpp:692`: the size limit of pasted text. Only the limit of a file is tested.

### Nits
6. `src/multisigtab.cpp:714`: chained `.arg()` after the label. The label `Club %1 %2` gives "Club 2 3 (3 of %3)" (run): a false k in the account list to pay from. Use one `.arg(a, b, c)`. The full address stands below it.
7. `src/multisigtab.cpp:839`: the file name goes into the status text as it is. On Linux a name may hold a line end or a direction mark, so a co-signer can add a line of their own to the message. By reading. Cut it and replace control characters.
8. `src/multisigtab.cpp:942` ff., `src/multisig.cpp:476`: an opened payment that never expires, or expires at height 499,999,999, is signed without a warning (run: Sign is on). The page shows the fact in plain type. A new payment refuses the same. A warning as for a high fee fits.
9. `src/multisigtab.cpp:830`: files chosen while a refresh started a recheck are dropped without a word (run: empty status, "0 of 3 signed"). Say so, or wait.
10. `src/multisigtab.cpp:1045`: a new signature need not be by a key of this wallet. Input (run): the sign answer holds the signature of co-signer 2. The wallet says "Signed." and still shows its own key as "not signed". No money risk.
11. `src/multisigtab.cpp:301`: a list that names one address twice is shown twice, and the sum counts it twice (run: 2.50 for 1.50).
12. `src/multisig.cpp:561`: `code.get<int>()` has no range check. 4294967292 becomes -4, which counts as "not held". By reading.

## Fix report F1 to F16, checked

I read the report as claims, and did not read the two earlier reviews. The number is the planted fault below.

| Finding | State | Evidence |
|---|---|---|
| F1 | closed | fault 53 caught |
| F2 | closed | fault 54 caught. The account file dialog also has its guard |
| F3 | closed | fault 20 caught. 2 levels only, before parsing. Quotes and backslashes are counted as the parser does |
| F4 | closed | fault 55 caught |
| F5 | closed | fault 56 caught, offscreen fonts only |
| F6 | closed | faults 9 and 57 caught |
| F7 | closed, too strict in one case | faults 18, 46, 47 caught. See finding 1 |
| F8 | closed | fault 58 caught |
| F9 | closed for joining, not for making | faults 59 and 60 caught. See finding 3 |
| F10 | closed | fault 1 caught. Extra inputs below |
| F11 | closed | fault 21 caught |
| F12 | closed | fault 61 caught |
| F13 | closed | fault 62 caught |
| F14 | closed | faults 6, 13, 14 caught |
| F15 | closed | faults 4 and 63 caught |
| F16 | closed for the shared-address client, not for the rest | fault 64 caught. See finding 4 |

## Hunt list

| Topic | Result |
|---|---|
| Amounts | Right for `1e-8`, `0.1e1`, `2.1e7`, `-0.0`. Refused: `-1e-8`, `1E-9`, `1e400`, `21000000.00000001`, `0.30000000000000004`, 20 digits. `20999999.999999999` is read as 21,000,000: it is the same double, so no reader of a double can tell |
| Whole numbers | Refused: 2^64-1, 2^63, 2^32+2, 2^31, -1, 2.0, true |
| Answer changes between decode and sign | Sign and send use the very text that was decoded. The signed file is decoded and compared again. A new connection blocks both |
| Slow answer after another choice | Dropped for the payment screens. Not for `askHolder` (finding 3) |
| Change not of the account, coin twice, signer twice, invalid signature counted | Refused, each with a test |
| Fee of newtx and decode | Compared. A high fee is marked, but not in the send question |
| Rich text | Labels are plain text. Table cells are plain. Tooltips hold no outside text |
| Duplicate fields, nesting, size of the account file | Refused |
| Payment file | Not parsed by the wallet. Size limit before the call. 20,002 outputs: 190 ms to open, 218 ms for each refresh (Release build) |
| State changes in the open, save and send dialogs | Guarded. See nit 9 |
| Copy and save | The bytes of the open payment. A file is read back |
| Optional and index access | None unguarded found in the shared-address files |

## Planted faults

66 planted one at a time in copies of the source, each built and run against all of `multisig_test`. 59 caught, 7 not caught, one of these equivalent.

| # | File in src/ | Fault | Caught by |
|---|---|---|---|
| 1 | multisig.cpp | zatOf: the 8-decimal check removed | `amounts`, `oddDescription` |
| 2 | multisig.cpp | zatOf: upper limit 21 million removed | `amounts` |
| 3 | multisig.cpp | zatOf: negative accepted | `amounts` |
| 4 | multisig.cpp | read(int): 2^31 limit removed | `accountFileRefused`, `signAnswerIsOdd` |
| 5 | multisig.cpp | read(int): JSON 2.0 accepted | `accountFileRefused`, `signAnswerIsOdd` |
| 6 | multisig.cpp | Description: same coin twice accepted | `oddDescription` |
| 7 | multisig.cpp | Description: same signer twice accepted | `sameSignerTwiceInOneFile` |
| 8 | multisig.cpp | Description: have not compared with the valid signatures | `oddDescription` |
| 9 | multisig.cpp | signedBy counts signatures that do not verify | `fileRefused`, `fewerThanK`, `invalidSignatureInAnyOrder` |
| 10 | multisig.cpp | Description: need not compared with k | **none** (finding 5a) |
| 11 | multisig.cpp | Description: complete not compared | `oddDescription` |
| 12 | multisig.cpp | Description: change to a foreign address accepted | `oddDescription` |
| 13 | multisig.cpp | isRecipient: network of a post-quantum recipient ignored | `oddDescription` |
| 14 | multisig.cpp | isRecipient: network of a transparent recipient ignored | `oddDescription`, `everyRecipient` |
| 15 | multisig.cpp | difference: expiry ignored | `fileRefused` |
| 16 | multisig.cpp | difference: amount of an output ignored | `recheckFindsAnother`, `signedFileIsAnother`, `differsInOneThing` |
| 17 | multisig.cpp | difference: coin amounts ignored | `fileRefused` |
| 18 | multisig.cpp | fitsNewTx: fee ignored | `newPaymentSaysTwoThings` |
| 19 | multisig.cpp | refuseFor: foreign signer accepted | `signerOutsideTheSet`, `accountComesLater` |
| 20 | multisig.cpp | Record: nesting limit 2 to 100000 | `accountFileRefused` |
| 21 | multisig.cpp | Record: a field twice accepted | `accountFileRefused` |
| 22 | multisig.cpp | Record: address not computed again | `accountFileRefused` |
| 23 | multisig.cpp | expired text: expiry 0 has no words of its own | `expiry` |
| 24 | multisig.cpp | overConnection: calls go out during a rescan | `overHttp` |
| 25 | multisigtab.cpp | run: a late answer of an older call is used | `oneThingAtATime` |
| 26 | multisigtab.cpp | run: a late error of an older call is used | **none** (finding 5b) |
| 27 | multisigtab.cpp | labels: text format left at auto (HTML) | `noHtml` |
| 28 | multisigtab.cpp | send question: text format left at auto (HTML) | **none** (finding 5c) |
| 29 | multisigtab.cpp | send question: default button is Yes | **none** (finding 5c) |
| 30 | multisigtab.cpp | sign: no recheck after a new connection | `newConnection`, `newConnectionNotChecked` |
| 31 | multisigtab.cpp | sign: amounts not checked allowed | `amountsNotChecked` |
| 32 | multisigtab.cpp | sign: expired payment allowed | `expiry` |
| 33 | multisigtab.cpp | sign: signed file not compared with the open one | `signedFileIsAnother` |
| 34 | multisigtab.cpp | sign: earlier signatures may go | `signedFileIsAnother` |
| 35 | multisigtab.cpp | combine: signers of the result not compared | `combinedFileIsAnother` |
| 36 | multisigtab.cpp | open: another payment is combined | `differsInOneThing` |
| 37 | multisigtab.cpp | send: gen not compared after the question | `changesDuringTheQuestion` |
| 38 | multisigtab.cpp | send: state not read again after the question | `changesDuringTheQuestion` |
| 39 | multisigtab.cpp | send: fee missing in the question | `combineAndSend` |
| 40 | multisigtab.cpp | send: only the first 12 recipients, without a word | **none** (finding 5d) |
| 41 | multisigtab.cpp | review: change not marked | `newPayment`, `coSign` |
| 42 | multisigtab.cpp | review: warning of a high fee removed | `highFeeWarning` |
| 43 | multisigtab.cpp | review: change counted as paid | `newPayment`, `coSign` |
| 44 | multisigtab.cpp | newtx: spending address not compared | `newPaymentIsAnother` |
| 45 | multisigtab.cpp | newtx: signatures in a new payment accepted | `newPaymentIsAnother` |
| 46 | multisigtab.cpp | newtx: expired or never accepted | `newPaymentExpiry` |
| 47 | multisigtab.cpp | newtx: later expiry accepted | `newPaymentExpiry` |
| 48 | multisigtab.cpp | open: size limit of a payment file removed | `notAPaymentFile` |
| 49 | multisigtab.cpp | paste: size limit removed | **none** (finding 5e) |
| 50 | multisigtab.cpp | account file: network changed while the dialog was open, not seen | none. Equivalent: a reconnect also clears `made`, which the same condition reads |
| 51 | multisigtab.cpp | finalize: "sent" not read | `sendNotConfirmedByNode`, `finalizeAnswerIsOdd` |
| 52 | multisigtab.cpp | refresh: a change of network without a new connection not seen | `listOfAnotherNetwork` |
| 53 | multisigtab.cpp | F1: an account that is gone is replaced by the first | `chosenAccountGoes` |
| 54 | multisigtab.cpp | F2: save, change during the dialog not seen | `paymentGoesWhileSaving` |
| 55 | multisigtab.cpp | F4: a payment described in another way is not blocked | `recheckFindsAnother, recheckKeepsUnsavedSignatures` |
| 56 | multisigtab.cpp | F5: Amount column behind the address | `reviewIsReadable` |
| 57 | multisigtab.cpp | F6: first file with an invalid signature opened | `invalidSignatureInAnyOrder` |
| 58 | multisigtab.cpp | F8: a reconnect does not end the rescan | `joinWithRescan` |
| 59 | multisigtab.cpp | F9: join, address of the getkey answer not compared | `getkeyAnswersAnother` |
| 60 | multisigtab.cpp | F9: every error counts as not held | `joinHolderNotKnown` |
| 61 | multisigtab.cpp | F12: a copy counts as saved | `pasteAndCopy` |
| 62 | multisigtab.cpp | F13: an unreadable row drops the earlier ones | `listFails, listWithAnOddRow` |
| 63 | multisigtab.cpp | F15: added not compared | `signAnswerIsOdd` |
| 64 | connection.cpp | F16: no return after the error handler | `overHttp (abort, exit -6)` |
| 65 | multisigtab.cpp | import: mykeys that are not of the account accepted | `importAnswersAnother` |
| 66 | multisigtab.cpp | make: k of the node's record not compared | `createChangedAfterwards` |

For some rows only the first three failing tests are named.

## What ran

- Ubuntu 24.04, Qt 6.4.2 from apt, GCC 13.2. `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release` with ccache, then all targets, the wallet too: 327 of 327 steps. CI uses Qt 6.5.3.
- `ctest`: 7 of 7 programs passed.
- `multisig_test`: 307 passed, 0 failed, 0 skipped.
- `tests/check-rpc-contract.py`: matches.
- 14 probe tests of my own, in a copy of `multisig_test.cpp` outside the tree. "(run)" above means one of these.

## Not verified

- No real node. Which `ismultisigchange` a node gives for finding 1 is open. Every other node answer is a fixture.
- The specification itself was not at hand, only what the repository says of it.
- The hook in the main window does not exist. When `onConnected` is called was taken from the header and the tests.
- The real dialogs were read, not run.
- No sanitizer or `_GLIBCXX_ASSERTIONS` build. No macOS, no Windows, no Qt 6.5.
