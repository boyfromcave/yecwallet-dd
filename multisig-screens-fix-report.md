c269afde5856ae5de27a649f9f800ccfac8bbb34

# Fix report: shared-address screens (b7/multisig-screens)

Six commits on top of 1e716ea963f3316911cdd95a25333add55a200de, fast-forward. All of F1 to F16 are closed. No finding was rejected.

## Findings

| Finding | Fix | Test | Fault caught (failing assertion) |
|---|---|---|---|
| F1 | The chosen address is kept in `payFrom`, apart from the combo box (src/multisigtab.cpp:715). When it is not in the list, nothing is chosen. | `chosenAccountGoes` (tests/multisig_test.cpp:1739), extended: three refreshes, a reconnect, the payment file, the first account shown without a choice | `currentIndex()`: actual 0, expected -1 |
| F2 | The container is copied before the dialog and compared after it (src/multisigtab.cpp:909). The same guard is on the account file dialog (src/multisigtab.cpp:550). | `paymentGoesWhileSaving` (tests/multisig_test.cpp:985), `createConnectionChangesInTheDialog` (tests/multisig_test.cpp:671) | With assertions: abort in `std::optional::_M_get`, `_M_is_engaged()` failed. Without the comparison: `contains("It changed while the dialog was open")` FALSE. Account file: `contains("Nothing was saved")` FALSE |
| F3 | Nesting deeper than 2 is refused before parsing (src/multisig.cpp:288). The wallet parses no other text of another person: payment files and pasted text go to the node as a string. | `accountFileRefused` (tests/multisig_test.cpp:312), rows 60,000 lists, 12,000 objects, nested after a backslash, after a quote | SIGSEGV after the row "too large" |
| F4 | The payment stays open and blocked, so it can be saved (src/multisigtab.cpp:920). It is blocked from the press of the button until an answer fits, so an error of the node blocks too. | `recheckKeepsUnsavedSignatures` (tests/multisig_test.cpp:969), `recheckFindsAnother` (tests/multisig_test.cpp:948), `newConnection` (tests/multisig_test.cpp:1598) | 7 failures, first `button("btnSign")->isEnabled()` FALSE in `amountsNotChecked`. Kept but not blocked: `!button("btnSign")->isEnabled()` FALSE |
| F5 | The Amount column stands before the address (src/multisigtab.cpp:659). Kind is "Recipient" or "Change"; the title of the table says where the change goes. | `reviewIsReadable` (tests/multisig_test.cpp:1332), width 700, also with the widest amounts | `tblInputs column 1: 453 to 609 of 604` |
| F6 | The first file is checked too (src/multisigtab.cpp:847). A bad file is named and the rest is still opened. If the open file is the bad one, the text says so (src/multisigtab.cpp:866). | `invalidSignatureInAnyOrder` (tests/multisig_test.cpp:1455), three orders; `fewerThanK` (tests/multisig_test.cpp:1431) | `lblProgress`: actual "0 of 3 signed (2 needed)", expected "2 of 3 signed (2 needed)" |
| F7 | Expiry 0, past, or later than asked is refused (src/multisigtab.cpp:794). Fee, inputs, change and expiry of the newtx answer are compared with the decode (src/multisig.cpp:433). | `newPaymentExpiry` (tests/multisig_test.cpp:860), `newPaymentSaysTwoThings` (tests/multisig_test.cpp:813), `newPaymentDropsTheChange` (tests/multisig_test.cpp:837), `newPaymentInputs` (tests/multisig_test.cpp:824) | `shown("tblOutputs")`: actual 1, expected 0 (never, past, 30 days, one block later). `contains("two different things")` FALSE for each field |
| F8 | Every start has one end. A reconnect sends it at once (src/multisigtab.cpp:196). | `joinWithRescan` (tests/multisig_test.cpp:632) | `ended.count()`: actual 2, expected 3. A call that never started: actual 1, expected 0 |
| F9 | The address of the answer must be the key asked for (src/multisigtab.cpp:518, src/multisigtab.cpp:622). Only the codes -4, -5 and -8 count as another co-signer (src/multisigtab.cpp:50). | `getkeyAnswersAnother` (tests/multisig_test.cpp:590), `joinHolderNotKnown` (tests/multisig_test.cpp:557) | Actual "this wallet", expected "not known". `!button("btnJoin")->isEnabled()` FALSE (-32603) |
| F10 | A value that is not the double of an 8-decimal amount is refused (src/multisig.cpp:86). The bundled parser keeps no text of the number. | `amounts` (tests/multisig_test.cpp:232) | `!zatOf(...)` FALSE (1.123456789). Truncating instead of rounding: `zat == parseAmount(good)` FALSE (0.29) |
| F11 | Field names are counted while the parser reads (src/multisig.cpp:320). | `accountFileRefused` (tests/multisig_test.cpp:312), rows k twice, k twice escaped | `contains("a field is there twice")` FALSE |
| F12 | A copy does not count as saved, and the text says to save the file too (src/multisigtab.cpp:703). | `pasteAndCopy` (tests/multisig_test.cpp:1518) | `asked.size()`: actual 0, expected 1 |
| F13 | With an unreadable row every earlier row stays, unless there is a newer one (src/multisigtab.cpp:306). | `listWithAnOddRow` (tests/multisig_test.cpp:1693) | Size of the list: actual 2, expected 3 |
| F14 | The same coin twice, a txid that is no hash, a recipient that is no address of this network: refused (src/multisig.cpp:367, src/multisig.cpp:400). | `oddDescription` (tests/multisig_test.cpp:1240), eight rows; `everyRecipient` (tests/multisig_test.cpp:1284) | `contains(says)` FALSE for "the same coin twice", "txid too short", "recipient is no address" |
| F15 | `added` is read with a range check (src/multisigtab.cpp:1039). | `signAnswerIsOdd` (tests/multisig_test.cpp:1132), row 4294967297 | `contains("does not fit the payment you checked")` FALSE |
| F16 | A 200 answer that is no JSON object calls the error handler and returns (src/connection.cpp:977). | `overHttp` (tests/multisig_test.cpp:1861) | `terminate called after throwing nlohmann::detail::type_error`, SIGABRT |

## Guards that nothing covered

"Caught" means: the rule was removed, a test failed, the rule was put back.

| Reviewer | Guard | Test or reason | Result |
|---|---|---|---|
| A | Missing amounts counted as checked | `amountsNotChecked` (tests/multisig_test.cpp:912), `decodeFieldMissing` (tests/multisig_test.cpp:1312) | caught |
| A | Amounts trimmed before the comparison | `amountsNotChecked` (tests/multisig_test.cpp:912): blanks around, null, true, a number, a list | caught |
| A | Old description kept after signing | `signedFileIsDescribedAnew` (tests/multisig_test.cpp:1116) | caught |
| A, B | Shared address of another network | `oddDescription` (tests/multisig_test.cpp:1240) | caught |
| B | Kind of the spending address | `oddDescription` (tests/multisig_test.cpp:1240), row "from the address of one key" | caught |
| A, B | Branch ID in the difference | `differsInOneThing` (tests/multisig_test.cpp:1152): as a second, signed and combined file | caught |
| A, B | Change mark in the difference | `differsInOneThing` (tests/multisig_test.cpp:1152) | caught |
| A | Combined file not compared with the open one | `differsInOneThing` (tests/multisig_test.cpp:1152): the combined file differs in one thing only, the signers are the same | caught |
| A | First description kept after combine | `combinedFileIsDescribedAnew` (tests/multisig_test.cpp:1477) | caught |
| A, B | Recheck ignored by Sign | `newConnectionNotChecked` (tests/multisig_test.cpp:1619): an unsigned payment, the list is read, the decode is not | caught |
| - | Recheck ignored by Send | `newConnectionNotChecked` (tests/multisig_test.cpp:1619) | caught |
| A, B | Second check after the send question | `changesDuringTheQuestion` (tests/multisig_test.cpp:1570): the payment expires, or the connection changes | caught, both halves |
| A, B | Record with k above 5 | `accountFileRefused` (tests/multisig_test.cpp:312), row 6 of 16 | caught |
| A | k as text | `accountFileRefused` (tests/multisig_test.cpp:312) | caught |
| A | Size limit of the account file | `accountFileRefused` (tests/multisig_test.cpp:312), row too large | caught |
| A, B | Source address of a new payment | `newPaymentIsAnother` (tests/multisig_test.cpp:760), row another shared address | caught |
| A | Any amount when the fee is taken from it | `newPaymentFeeFromAnotherAmount` (tests/multisig_test.cpp:791) | caught |
| A, B | Sum of the inputs | `oddDescription` (tests/multisig_test.cpp:1240), row inputs above all coins | caught |
| A, B | Sum of the outputs | `oddDescription` (tests/multisig_test.cpp:1240), row outputs wrap in 64 bits: 8,785 times 21,000,000. A sum that does not wrap is also refused by "in - out is the fee" | caught |
| A | Node amount truncated | `amounts` (tests/multisig_test.cpp:232) | caught |
| A, B | Written file not read back | `filesAreReadAgain` (tests/multisig_test.cpp:1007): Linux only, the test replaces `rename()` | caught |
| B | Record k above n | `accountFileRefused` (tests/multisig_test.cpp:312), row "k 4 of 3, no address". Not equivalent: `sharedAddress()` gives an empty text here, and an empty `address` field equals it | caught |
| B | Record n above 16 | `accountFileRefused` (tests/multisig_test.cpp:312), row 17 keys. Not equivalent, for the same reason | caught |
| B | Fee in the difference | Equivalent. `Description::fromJson` refuses any fee that is not inputs minus outputs, and inputs and outputs were compared before | no test needed |
| B | More signers than n | `oddDescription` (tests/multisig_test.cpp:1240), row four signers of three. Not equivalent when the wallet does not know the account: `refuseFor()` is not asked then | caught |
| B | `joinAsked` in `join()` | Equivalent. `updateCreate()` keeps `btnJoin` off until `joinAsked`, and only that button calls `join()` | no test needed |
| B | Record 1 of 1 | `accountFileRefused` (tests/multisig_test.cpp:312) | caught |
| B | Difference for fewer outputs | `differsInOneThing` (tests/multisig_test.cpp:1152), rows output less, output more | caught |
| B | k and n in the difference | `differsInOneThing` (tests/multisig_test.cpp:1152), with an unknown account | caught |
| B | Shared address in the difference | `differsInOneThing` (tests/multisig_test.cpp:1152) | caught |
| B | List row against its record | `listRowIsNotItsRecord` (tests/multisig_test.cpp:1717): address, k, n, keys, mykeys | caught, one fault for each of address, k, n and keys |
| B | newtx: unmarked rest | `newPaymentIsAnother` (tests/multisig_test.cpp:760), `newPaymentWithAnExtraOutput` (tests/multisig_test.cpp:781) | caught |
| B | newtx: other shared address, amount, recipient with amount | `newPaymentIsAnother` (tests/multisig_test.cpp:760), now with unsigned files whose newtx fields fit | caught |
| B | Count of new signatures | `signAnswerIsOdd` (tests/multisig_test.cpp:1132), rows 0 and 2 | caught |
| B | txid of finalize | `finalizeAnswerIsOdd` (tests/multisig_test.cpp:1559). A line end after the hash is refused now too | caught |
| B | Warm-up code of getkey | `joinHolderNotKnown` (tests/multisig_test.cpp:557) | caught together with -32603, which fails first |
| B | List forgotten on a network change | `listOfAnotherNetwork` (tests/multisig_test.cpp:1728) | caught |
| - | Rows of pq_multisig_static.json | `vectorPolicies` (tests/multisig_test.cpp:336) (three networks), `vectorRecords` (tests/multisig_test.cpp:358), `vectorInvalidAddresses` (tests/multisig_test.cpp:367) | data in tests/data/multisig/vectors.json |
| - | k 4 of 3, 17 keys, 6 of 16, 1 of 1, k negative, 2^32 + 2, 2.0, text | `accountFileRefused` (tests/multisig_test.cpp:312) | done |
| - | Each decode field missing | `decodeFieldMissing` (tests/multisig_test.cpp:1312): 23 fields | done |
| - | Sign answer: container missing or null, added null, text, 1.0, -1 | `signAnswerIsOdd` (tests/multisig_test.cpp:1132) | done |
| - | Import answer: mykeys 1, null, true; another k | `importAnswersAnother` (tests/multisig_test.cpp:619). k and n are read and compared now (src/multisigtab.cpp:578) | caught |
| - | Finalize answer: sent null, text, 1; a txid that is not a hash | `finalizeAnswerIsOdd` (tests/multisig_test.cpp:1559) | caught |

## Totals

- Faults planted: 83. Caught: 81. Not caught: 2, the two equivalent ones above.
- `multisig_test`: 307 passed, 0 failed, in the normal build (no build type set) and with `-D_GLIBCXX_ASSERTIONS`.
- The full wallet builds (Qt 6.4.2, Ubuntu 24.04). `ctest`: 7 of 7 programs passed.
- The check in `cleanup()` stays: no secret on a screen, nothing in the log. The new code writes no log.

## Contract points to settle with the node

They are in docs/multisig.md under the same heading. The reading of the wallet:

1. `mykeys` in import and list is a list of addresses.
2. `network` in decode is main, test or regtest, and `branchid` is text.
3. getkey has no named error for a key that is not held. The wallet takes the codes -4, -5 and -8 as "not held".
4. import on a locked wallet has no named field for "did not search".

One more, found in this round: `change` of newtx is read as an amount, 0 without a change output. If the node leaves it out or sends null, every payment without change is refused.

## Deviations

- src/connection.cpp is not a file of this package. It has the small guard that F16 allows: one condition changed, one `return` added.
- The wallet now calls `getblockcount`, which is not in the contract. It does so only when a new payment expires later than the wallet's own tip allows. The node may be a block ahead, and a false refusal would leave its coins locked. If the node gives no height, the payment is refused.
- F6: a first file with an invalid signature is still opened when it also has k valid ones. Specification 4.3 says that finalize ignores invalid records, so such a payment can be sent.
- F9: the claim of the last commit title was made true by narrowing the code. An error with another code, such as -1, is now "not known", and the account file cannot be added until the node answers.
- F5: at a width of 700, very large amounts (tested with 10,888,888.88888888 YEC) push the last letters of the address behind the scroll bar. The amounts stay in sight. With ordinary amounts both fit.
- Existing tests changed because the behaviour changed: `recheckFindsAnother`, `newConnection`, `fewerThanK`, `reviewIsRight` (the word "Change"), `newPaymentIsAnother`, `newPaymentWithAnExtraOutput`.

## Rest of F16, not changed

- `Connection` passes the text "Unknown error" to the error handler. `doRPCWithDefaultErrorHandling` then indexes that text with `parsed["error"]`, which by reading the code throws. This was so before. It does not touch the shared-address client, which reads errors with `field()`.

## Not verified

- No real node: no node line has these RPCs yet. All answers come from the contract.
- The hook in the main window does not exist yet. That `rescanStarted` and `rescanEnded` drive the busy dialog rightly was not tried.
- macOS and Windows were not built. The stack limit of F3 was not measured on Windows; the guard does not depend on it.
- The layout of F5 was measured with the offscreen platform and its fonts only.
