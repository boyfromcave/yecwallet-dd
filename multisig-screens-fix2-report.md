6c70664c211bbde3f74b8ab61a7cede08356af6a

# Fix report 2: shared-address screens (b7/multisig-screens)

Three commits on top of c269afde5856ae5de27a649f9f800ccfac8bbb34, fast-forward. All findings of reviews C and D are closed, nits included. None was rejected.

## Findings

C1 is finding 1 of review C, D1 is finding 1 of review D. Tests are in tests/multisig_test.cpp.

| Finding | Fix (file:line) | Test | Fault caught (failing assertion) |
|---|---|---|---|
| G1 (C1, D1, lead a) should: pay to the shared address itself is refused | `change` is compared with the output left after the recipients are taken out, 0 without one (src/multisigtab.cpp:824, src/multisig.cpp:433). An unmarked output is taken for a recipient first, so equal amounts work (src/multisigtab.cpp:817). For every other payment the check is the same as before: a recipient that is not the shared address can never carry the change mark. | `payToSelf` (923), 15 rows: 7 taken (one output, two, three with another recipient, equal amounts, marked or not), 8 refused. `payToSelfSignAndSend` (957). `newPaymentSaysTwoThings` (864) unchanged | Sum of all marked outputs: 7 rows fail, first `shown("tblOutputs") == taken` FALSE. Change not compared: 5 fail. Marked output taken first: "the change has the same amount" fails. Two outputs left over: `newPaymentWithAnExtraOutput` fails. Left-over output not marked: 3 fail |
| G2 (C2, D2, lead b) should: the end of a send is lost | "Close" is off while the node sends (src/multisigtab.cpp:1028, 936). A new connection, no answer or an odd answer is remembered (171, 1156, 1146), also when a signature is added (865). The page says so in red until a transaction ID comes (1077). "Close" then asks first and says it once more afterwards (939). A refusal of a later try does not hide it (1158). The transaction ID stays on the page after a new connection (1078). A change during the send question is told (1134). | `closeWhileSending` (1763), `outcomeNotKnown` (1793, 4 ways), `closeWithoutKnowing` (1840), `sendRefusedByNode` (1858), `changesDuringTheQuestion` (1972) | 14 faults, one for each part. Among them: `!button("btnClose")->isEnabled()` FALSE; `text("lblSendHint").contains(unknown)` FALSE; `asked.last().contains(unknown)` FALSE; `contains("Nothing was sent now")` FALSE |
| G3 (D3) should: "this wallet" for a key of another node | Answers of an earlier connection are dropped (src/multisigtab.cpp:543). A new connection sets each holder to "not checked yet" and asks again, once (167, 182). "My key" is emptied when the new wallet does not hold it (553). | `holderAfterANewConnection` (593), `myKeyAfterANewConnection` (626) | Actual "this wallet", expected "not checked yet". 5 faults |
| G4 (C5, D4) should: a 200 answer that is no object ends the wallet | Any body that is no object goes to the handlers as "no JSON" (src/connection.cpp:972, 980). The default handler tests each field (src/connection.cpp:1042). The handler of z_sendmany had the same fault (src/zcashdrpc.cpp:363). | `overHttp` (2287): 8 bodies, status 200 and 500, both handlers | Old handler: SIGABRT, unhandled exception, for each of the two. Text passed on: `noJson` FALSE, for 200 and 500 |
| G5 (D5a) should: `need` equals `k` is not tested | None needed (src/multisig.cpp:397) | `oddDescription` (1377), row "need alone" | `contains(says)` FALSE |
| G6 (D5b) should: a late error is not tested | None needed (src/multisigtab.cpp:207) | `lateError` (1868): payment closed, new connection | `text("lblReviewStatus").isEmpty()` FALSE |
| G7 (D5c) should: the real question is not tested | None needed (src/multisigtab.cpp:77, 78) | `realQuestion` (1555): the real dialog, Enter and Escape send nothing | `plain` FALSE; `cancel` FALSE |
| G8 (D5d) should: "and N more" is not tested | None needed (src/multisigtab.cpp:1129) | `questionWithManyRecipients` (1530): 12, 13, 14 | `contains("and 1 more, ...")` FALSE |
| G9 (D5e) should: size limit of pasted text is not tested | None needed (src/multisigtab.cpp:725) | `pasteTooLarge` (1889): the limit, and one more | `contains("no payment in the clipboard")` FALSE. One too low: calls 0, expected 1 |
| G10 (C3) nit: "holds none of its keys" | "none of its keys was found", and what to do after a restore (src/multisigtab.cpp:672). Same for the address made here (595). | `joinWatchOnly` (546) | `contains("watch only: none of its keys was found")` FALSE |
| G11 (C4) nit: 5 recipients in sight | The table is as high as its rows, up to 40 (src/multisigtab.cpp:45). Above 40 the page says how many lines there are (1053). | `everyRecipientInSight` (1506): 2, 15, 40 and 61 lines, width 1000 and 700 | Line 15 of 15: 448 of 171. Line count not said: 0, expected 1 |
| G12 (D6) nit: `%` in a label | One `.arg()` with all values (src/multisigtab.cpp:747) | `nameWithAPlaceholder` (2128) | "Club 2 3 %3 (3 of %3)" |
| G13 (D7) nit: file name in the status | `oneLine()`: control and direction characters become "?", cut to 80 (src/multisig.cpp:485). Used for file names (src/multisigtab.cpp:248, 253, 718), a typed key (525), network and keys of an account file (src/multisig.cpp:264, 275). | `oddNames` (1902) | 8 faults, one for each use, the cut and the direction marks |
| G14 (D8) nit: no expiry warning | A warning beside the height: never, or later than any wallet makes, tip + 1 + 34,560 (src/multisig.cpp:474, src/multisigtab.cpp:1061) | `lateExpiryWarning` (1545), both sides of the limit | `contains("WARNING") == warned` FALSE. 3 faults |
| G15 (D9) nit: chosen files dropped | The page says that nothing was opened (src/multisigtab.cpp:871) | `openWhileBusy` (1936) | `contains("nothing was opened. Open the files again")` FALSE |
| G16 (D10) nit: new signature by another key | A new signature has to be by a key of this wallet, else the signed file is discarded (src/multisigtab.cpp:1104). With nothing added the text no longer claims "already signed". | `signedByAnother` (1242) | `contains("does not fit the payment you checked")` FALSE |
| G17 (D11) nit: an address twice in the list | Shown and counted once, and the list is reported as odd (src/multisigtab.cpp:325) | `listNamesOneTwice` (2114) | Size of the list: actual 3, expected 2 |
| G18 (D12) nit: code without a range check | A code that no int holds is "refused, code unknown" (-1), never another code (src/multisig.cpp:576) | `overHttp` (2287): 7 codes | `code == read` FALSE for 4294967292 and for 18446744073709551612 |

## What ran

- Ubuntu 24.04, Qt 6.4.2 from apt, GCC 13.2, `cmake -G Ninja -DCMAKE_BUILD_TYPE=Release`, all targets, the wallet too.
- `ctest`: 7 of 7 programs passed.
- `multisig_test`: 344 passed, 0 failed, 0 skipped (307 before).
- `multisig_test` without a build type and with `-D_GLIBCXX_ASSERTIONS`: 344 passed, 0 failed.
- Faults planted: 56. Caught: 56. Each ran against the whole `multisig_test`. 55 are for the findings above, one more near signing (`difference()` ignores an amount: 6 tests fail).
- Each fault was put into a copy of one source file, compiled apart (`-O0`) and linked with the other objects. The tree itself never held a fault, so there was nothing to revert.
- One fault was not caught at first: the first guard of "Close" while sending. A second guard behind the question did the same. The second one was unreachable otherwise and is removed; the fault is caught now.
- `tests/check-rpc-contract.py`, `check-version.sh --warn` and the copy check: pass.

## Deviations

- src/connection.cpp and src/zcashdrpc.cpp are not files of this package. G4 needs them. Only the error paths changed.
- G2: "Close" is off during a send, for 120 seconds at most. The reviews also allowed a question. The answer is worth more than an early close.
- G2: "Send" stays on when the outcome is not known. The same file again is harmless, and its answer can settle the matter.
- G5 to G9 needed no change of the code, only tests.
- G11: a payment with more than 40 lines still scrolls inside the table. One of 20,000 lines would make the page unusable otherwise.
- G16: when the list of the wallet's keys is out of date, a good signature may be discarded. After the next refresh it can be made again.
- Error texts about a file name the file, no longer its whole path.
- Existing tests changed because the behaviour changed: `expiry` ("never expires" has a warning now), `joinWatchOnly` (the text). `changesDuringTheQuestion`, `oddDescription` and `overHttp` were extended.

## Limits

- A send that never left the wallet (not connected, a rescan is running) also counts as "not known". This errs on the safe side.
- The warning about a send belongs to the open payment. It is gone once the user has closed the payment after the question, or ended the wallet.

## Not verified

- No real node. That a node marks a recipient by its address, and what `change` says then, is read from the fixtures. The wallet takes both ways of marking. If a node counts such a recipient into `change`, the payment is refused. docs/multisig.md names the point.
- The hook in the main window does not exist yet.
- Qt 6.5.3 of the CI, Windows and macOS were not built. The file name test with a line end does not run on Windows.
- The height of the recipients table was measured with the offscreen platform and its fonts only.
