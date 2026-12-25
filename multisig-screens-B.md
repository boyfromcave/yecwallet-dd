# Review of b7/multisig-screens

**CHANGES NEEDED** (1e716ea963f3316911cdd95a25333add55a200de, against merge base 616cf2d94)

No blocker: I found no way to sign or send a payment other than the one shown. Two crashes, one dead end when combining,
one unchecked field and several gaps in the tests should be fixed before the hook. The full wallet and `multisig_test`
build with Qt 6.4.2 (Ubuntu 24.04), and the branch's own `multisig_test` passes.

## Findings

1. **should: a small account file can crash the wallet.** `src/multisig.cpp:275` parses up to 64 KB from another person
   with json.hpp 3.3.0, which frees nested values recursively. `[` repeated 60,000 times crashes the Debug test program with
   the usual 8 MB stack. The parser alone, built with `-O2`, survives with 8 MB, crashes from 60,000 levels with 2 MB and
   from 32,000 with 1 MB. A Windows build has a small default stack (not run on Windows). Refuse deep nesting before
   parsing: a record needs two levels. Add the test.
2. **should: the save dialog can outlive the payment.** `src/multisigtab.cpp:826-831`: `saveFn` runs an event loop. If the
   connection comes back meanwhile and the recheck closes the payment (`current.reset()`), `current->container` is read from an
   empty optional. Reproduced: `_GLIBCXX_ASSERTIONS` aborts; without it the freed memory is written to the file and the screen
   says "Saved". Copy the container before the dialog and compare `current` after it, as `send()` does with `gen`.
3. **should: a file with an invalid signature, opened first, blocks the good ones.** `src/multisigtab.cpp:783` takes the first file
   without the check of line 791. Every good file after it then fails in `pqmultisig_combine` (spec 4.4, rule 3), and the
   screen says "signer1.ypmt was not taken", which names the good file. Opening [bad, good, good] of a 2-of-3 stays at 0 of 3.
   In the other order the two good files combine. Spec 4.4 allows leaving the bad file out: let a good file of the same payment
   replace it, or say that the open file is the bad one and has to be closed.
4. **should: a new payment is not checked against the chosen expiry.** `src/multisigtab.cpp:736-745` says it verifies "the
   payment that was asked for", but accepts "never expires", 30 days instead of 1, and a height already past. Spec 4.3: `newtx`
   never makes a payment without an expiry, and the height is at most `tip + 1 + expirydelta`. `fee`, `inputs`, `change` and
   `expiryheight` of the `newtx` answer are not read either: a decode with fee 0.7 while `newtx` says 0.00033515 is taken, with
   only the high-fee warning. Refuse expiry 0 or later than asked, and compare these fields.
5. **should: tests that pass with the rule removed.** I removed 59 rules one at a time; 26 removals went unnoticed (list
   below). The ones that matter:
   - `newPaymentIsAnother` (`tests/multisig_test.cpp:589`): its three fixtures all carry a signature, so the "no signers" rule
     refuses them all. With the recipient and amount check removed, it still passes.
   - One unmarked extra output, not change, in a new payment. The existing test has two left over, so the count catches it.
   - A signed or combined file that **drops an output** (`src/multisig.cpp:361`), or changes the change mark or branch ID.
   - "Check again" after a new connection as a condition for **signing** (`src/multisigtab.cpp:859`): `newConnection` uses a
     payment this wallet has already signed, so Sign is off for another reason.
   - The state check after the send question, `txid` of `finalize`, the read-back of a saved file, k above 5 and n = 1 in a file.
6. **should, before the hook: `rescanEnded` can be missing.** If the connection is new while an import with a rescan runs, the
   late answer is dropped (`src/multisigtab.cpp:178`, `:184`) and `rescanEnded` (`:550`, `:563`) is never sent. Seen: started 1,
   ended 0. A hook that pairs it with `beginSyncRescan`/`endSyncRescan` would leave its busy dialog open.
7. **nit: any answer to `pqmultisig_getkey` counts as "this wallet"** (`src/multisigtab.cpp:500`, `:590`), even `null` or another
   address. Compare `address`. Every unnamed error, such as -32603, counts as "another co-signer" (`:49`), which the
   last commit's title says it does not. The import answer corrects this later.
8. **nit: node amounts go through a double** (`src/multisig.cpp:79`). All 2,000,000 random amounts came back exact, so no money error
   follows. But amounts with more than 8 decimals are rounded silently (0.000000004 becomes 0) instead of refused.
9. **nit: a duplicate key in an account file is accepted** (last one wins; `:245` counts after merging). Harmless: the rebuilt
   record is what is imported. The spec says "exactly these fields".
10. **nit: the list can lose a row.** `src/multisigtab.cpp:298` keeps the old list only if the new one is shorter. One new row plus one
    unreadable old row drops the old one, while the text says it is "shown as it was before".
11. **nit: decode answers are not checked for form:** the same coin twice, a `txid` that is no hash, and a recipient that is no
    address or is of another network are shown, and can be signed. The node refuses such containers (spec 4.4, row 7).
12. **nit: `added` is cut to 32 bits** (`src/multisigtab.cpp:955`): 4294967297 is read as 1.
13. **nit: `pq_multisig_static.json` is not used by the tests.** I ran its records, invalid addresses and policies against this
    code: 75 rows, none wrong (accept or refuse, and addresses; not the error names).

## Acceptance rows of CL-4 and their tests

| Row | Test | Proves it? |
|---|---|---|
| 1 Create: k, n, "My key", paste, load, scan (as typing) | `create`, `limits`, `cosignersFromFile` | yes |
| 1 Refuse duplicate, checksum, SLH-DSA, Bonsai, other network | `cosignerRefused` (11 rows) | yes |
| 1 Address only after saving, with the loss warning | `create`, `importAnswersAnother` | yes; the read-back of the file is not tested |
| 2 Join, own key or watch only | `joinWithKey`, `joinWatchOnly`, `joinHolderNotKnown`, `accountFileRefused` | yes; k above 5, n = 1 missing |
| 3 Spend, node's fee, save | `newPayment`, `newPaymentFeeFromAmount`, `newPaymentIsAnother` | partly: findings 4 and 5 |
| 4 Review before signing; "never expires" | `coSign`, `expiry`, `reviewIsRight` | yes |
| 4 Sign off unless `amounts` is "checked" | `amountsNotChecked` | yes; missing field or number refused, not tested |
| 5 Load several, "2 of 3 signed", send | `combineAndSend` | yes; bad file first missing (finding 3) |
| 6 Own list, apart from the spendable total | `accounts`, `listFails` | yes, in the tab; the main total needs the hook |
| 7 Shown only when scheduled, active or an account exists | `whenShown` | yes |
| Refuse: file of another transaction | `fileRefused`, `signedFileIsAnother` | yes |
| Refuse: changed amount or recipient | `fileRefused`, `signedFileIsAnother`, `recheckFindsAnother` | yes; dropped output missing |
| Refuse: signature by a key outside the set | `signerOutsideTheSet`, `accountComesLater` | yes |
| Refuse: same signer twice | `sameSignerTwiceInOneFile`, `fileRefused` | yes |
| Refuse: fewer than k on send | `fewerThanK` | yes |
| Refuse: expired | `expiry`, `expiredByTheNode` | yes |
| No secret on a screen or in the log | `cleanup()` after every test, `overHttp` | yes for unknown fields; not for error texts |
| Expiry can be set, 4 to 34,560 | `newPayment` (field limits) | the field yes; the result no (finding 4) |

## Inputs tried (all run)

| Input | Result | Test in the branch |
|---|---|---|
| Account file, duplicate `k` | accepted, last value | none (9) |
| Account file, duplicate `address`, last one wrong | "was changed" | none |
| k = 4 of 3; 17 keys; 6 of 16; 1 of 1 | "number of co-signers does not fit" | only k = 0 and n = 4 |
| k negative, 2^32+2, 2^64-1, 2.0, "2" | "damaged" | none |
| 60,000 nested lists | **crash** (1) | none |
| Key in upper case or with a space at the end | "typing mistake" | `cosignerRefused` in part |
| Typed address with a space at the end; lower case | trimmed and accepted; "typing mistake" | none |
| Main-network transparent payee on regtest | passed to the node, no message by the wallet | none |
| 100 MB as account file, as payment file | "too large", within 3 ms | `notAPaymentFile` (3 bytes above the limit) |
| `amounts`: "Checked", " checked" | shown as NOT CHECKED, Sign off | `amountsNotChecked` |
| `amounts`: missing, number, true, null | "not complete" | none |
| Each of the 14 other decode fields missing | "not complete" | only `fee` |
| Extra field in decode | ignored | every test |
| Signed file drops an output (into the fee; fee left) | "1 outputs instead of 2"; "contradict each other" | none (5) |
| Change to a third party | "is not the shared address" | `oddDescription` |
| Two change outputs: new payment; opened file | "another payment"; shown, both marked as change | none |
| New payment: change dropped into the fee | **taken**, high-fee warning (4) | none |
| New payment: expiry 0, 30 days, in the past | **taken** (4) | none |
| Opened file: expiry 0; 34,561 blocks | "never expires"; "about 30 days" | `expiry` for 0 |
| Expiry field: 0, 3, -5, 34561 | becomes 4, 4, 4, 34560 | `newPayment` |
| Typed amount: negative, 20 digits, 9 decimals, 1e8, NaN | "is not an amount" | `amounts` |
| Decode: negative amount or fee, fee as text, 21,000,001 | "not complete" | `amounts` (reader only) |
| Decode: 8,785 inputs of 21,000,000 | "not complete"; no overflow, the sum is checked at every step | none |
| Same signer in two files | "The same co-signer counts once" | `fileRefused` |
| Invalid signature first, then two good files | **good file blamed, stuck** (3) | none |
| Decode names another shared address | shown, "does not know the shared address", Sign off | `cannotSign` in part |
| `sign`: `container` missing; `added` null, "1", 1.0, -1 | refused | none |
| `import`: `mykeys` 1, null, true; `k` other than asked | refused; accepted (`k` not read) | none |
| `finalize`: `sent` null, "true", 1; `txid` "zz" | "did not confirm" | `sendNotConfirmedByNode` (`sent` false) |
| Reconnect during the save dialog; during a rescan | **empty optional read** (2); **no end signal** (6) | none |

Rules removed, 59 runs: 33 caught, 26 not. Not caught:
- **No change in behaviour, another check refuses** (5): record k above n; record n above 16; fee in `difference`; more signers than n;
  `joinAsked` in `join()` (the button is off).
- **Untested** (21): record k above 5; record 1-of-1; `difference` for fewer outputs, change mark, branch/k/n, shared address;
  input sum bound; output sum bound; spender's address kind and network; list row against its record; `newtx` unmarked rest, other shared address,
  amount, recipient with amount; recheck before signing; count of new signatures; state after the send question; `txid`;
  file read-back; warm-up code of `getkey`; list forgotten on a network change.

## RPC shapes against spec 4.3

| Call | Sent | Read | Verdict |
|---|---|---|---|
| `create` | `k` number, array of addresses | `record`, `address` (own computation compared) | fits; other fields unread |
| `newkey` | none | `address` (Falcon, network, duplicate) | fits |
| `getkey` | address | nothing | fits; finding 7 |
| `import` | record object, label, rescan, height only with rescan | `address`, `mykeys` | fits; `keysearch` left at its default |
| `list` | none | all ten fields, each required | fits; a missing or odd field hides the row, with a message |
| `newtx` | address, `[{address, amount}]` with the amount as text, `{expirydelta, subtractfee}` | `container` | fits; finding 4 |
| `decode` | container | all fields, each required | fits; `vout` above 2^31-1 is refused |
| `sign` | container | `container`, `added`; `have`, `complete` from a new decode | fits |
| `combine` | one array of containers | `container`; the rest from a new decode | fits |
| `finalize` | container, `true` | `sent`, `txid` | fits |
| `getblockchaininfo.pqfeatures.multisig` (N-1) | | state and height through the feature gate | fits; `maxk`, `maxn` unread, 5 and 16 fixed |
| `validateaddress` (N-3) | not called | | the wallet decodes addresses itself |

No mismatch found. All 23 error names of spec 4.3 have a text, and names are compared before `: `. The spec leaves these open, and the
wallet assumes one reading. Settle them with the node before CL-24, because a wrong guess hides every account:
- `mykeys` in `import` and `list` is a list of addresses, not a number.
- `network` in `decode` is "main", "test" or "regtest", as in the record; `branchid` is text.
- `getkey` has no named error for a key that is not held.
- `import` on a locked wallet "says that it did not search", but no field is named for it. The wallet shows "watch only".

## Money

Typed amounts are whole zatoshi without floating point. Negative, zero, over 21,000,000 and more than 8 decimals are refused. Amounts go
to the node as text with 8 decimals. The fee shown has to equal inputs less outputs, with 8 decimals, and above 0.05 YEC it has a
warning. The one use of a double is finding 8.

## Not verified

- Any real node: every answer is a fixture or my change to one. Whether the node refuses a foreign transparent address is not checked.
- Windows and macOS; a Release build of the wallet (built as Debug).
- The hook into the main window, which does not exist yet, and the look of the screens by eye.
- The other test programs of the wallet, except `featuregate_test` and `nodecompat_test`, which pass.
