# CHANGES NEEDED

Subject: `1e716ea963f3316911cdd95a25333add55a200de` against base `616cf2d94111e6b853ec4cef408997bf9df68f1c`.

The core of the co-sign flow holds. What is shown is the node's decode of the same text that goes to
`pqmultisig_sign`; files are read once; the signed file is decoded and compared again before it is kept; Sign is off
unless `amounts` is exactly `"checked"`. I found no way to sign something other than what is shown. The changes asked for
are findings 1 to 6: two defects around that flow, a crash on a hostile file, a lost-signature case, a column that can be
out of sight, and tests for guards that nothing covers today.

## Findings

1. **should: the paying account changes silently.** `src/multisigtab.cpp:667-675`. The comment promises "never another
   address than the one chosen". When the chosen account leaves the list, the index becomes -1 for one update only. At the
   next update `chosen` is empty and the refilled combo box selects the first account by itself. `onConnected()` clears
   the list, so every reconnect does this. Reproduced: account 2 chosen, recipient typed, `onConnected()`, refresh,
   "Make the payment file": `pqmultisig_newtx` was sent for account 1 with the typed recipient kept. The "From" line does
   show it, but the user chose something else. Remember the chosen address apart from the combo box.
   `chosenAccountGoes` (`tests/multisig_test.cpp:1081`) refreshes once and so misses it.
2. **should: use of a closed payment while the save dialog is open.** `src/multisigtab.cpp:826-831`. `savePayment()` tests
   `current`, opens the dialog (which runs the event loop), then uses `current->container` without testing again. A
   reconnect in between runs `recheck()`, which can do `current.reset()` (line 844). Reproduced: with
   `-D_GLIBCXX_ASSERTIONS` it aborts in `std::optional`; without, it reads a destroyed object. Copy the container before
   the dialog, as `saveAccountFile()` does with its record, and test `current` again after it.
3. **should: a small account file can crash the wallet.** `src/multisig.cpp:275`. Nested arrays (`[[[[...`) inside the
   64 KiB limit overflow the stack in the bundled JSON library 3.3.0 when the value is destroyed. Reproduced: SIGSEGV in the
   debug build with an 8 MiB stack; with `-O2`, depth 32,700 crashes on a 1 MiB stack and passes on 8 MiB. Refuse deep
   nesting before parsing (the record needs depth 2).
4. **should: "Check again" can throw away unsaved signatures.** `src/multisigtab.cpp:836-846`. If the node's new answer is
   incomplete or does not fit, the open payment is closed without a question, even when `unsaved` is true. Reproduced with
   a combined 2-of-3 and an answer without `amounts`. The header says an open payment stays because its newest signatures
   may not be saved. Keep it, blocked by `recheck`, so that it can still be saved.
5. **should: amounts can be out of sight next to an enabled Sign button.** `src/multisigspend.ui:75`. At a width of 700 with a
   change output, the Amount column of the recipients table lies wholly behind a horizontal scroll bar. The table also shows
   about five rows at a time. The total and the number of recipients are visible, the single amounts are not. At 1000 it is
   fine. `reviewIsReadable` (`tests/multisig_test.cpp:842`) checks labels only, not the tables. Let the address column
   shrink or wrap, or shorten the "Kind" text, and test the columns.
6. **should: money guards without a test** (code correct, see the fault table). The first is the central one:
   - `amounts` missing from the answer: treating it as "checked" passes the whole suite. Also `" checked "`.
     `amountsNotChecked` (line 643) tries only wrong words. Add missing, null, `true`, a list, and blanks.
   - Sign blocked by `recheck` after a new connection. `newConnection` (line 1007) uses a payment already signed by this
     wallet, so the button is off for another reason.
   - Source address of a new payment, and the amount when the fee is taken from it.
   - Sum of inputs or outputs above 21,000,000; branch ID in the comparison; the comparison after combine.
   - `k` above 5, `k` as text and the size limit of an account file. The `records` and `policies` of
     `pq_multisig_static.json` would cover much of this; the branch tests only the worked example of 3.8.
7. **nit: floating point in the reader.** `src/multisig.cpp:79-84` goes through `double`. It is exact for every 8-decimal
   amount I tried (1,500,000 values, including the 700,000 highest), but more than 8 decimals are rounded, not refused
   (`1.123456789` is read as 1.12345679, `1e-9` as 0). Entry and sums are integer. A fault that truncates instead of
   rounding is not caught by a test.
8. **nit: duplicate fields in an account file are accepted**, the last one wins (`src/multisig.cpp:245` counts after the
   parser has merged them). No harm found: only the rebuilt record is passed on. "Exactly these fields" is not met.
9. **nit: "Copy as text" counts as saved** (`src/multisigtab.cpp:659`), so closing asks nothing, although the clipboard is
   soon overwritten.
10. **nit, not from this branch:** `src/connection.cpp:977-981` calls the error handler and then still the success handler
    when a 200 answer is not JSON, and indexes a discarded value. The new `Client` guards against two answers, not against
    an exception from that index.

## Planted faults

Each was built alone and run against the branch's `multisig_test`.

| Fault | Caught by (first failing assertion in `tests/multisig_test.cpp`) |
|---|---|
| Sign ignores `amounts` | `amountsNotChecked`, line 647 |
| `amounts` compared without case | `amountsNotChecked`, "Checked", line 656 |
| Missing `amounts` counts as "checked" | **not caught** |
| `amounts` trimmed before the comparison | **not caught** |
| Signed file not compared with the checked one | `signedFileIsAnother`, line 762 |
| Signatures that were there may vanish after signing | `signedFileIsAnother(signer3)`, line 762 |
| After signing, the old description is kept but for the signers | **not caught** |
| Same signer twice accepted | `sameSignerTwiceInOneFile`, line 910 |
| Signer outside the set accepted | `signerOutsideTheSet`, line 917 |
| Invalid signature counts | `fileRefused(invalid signature)`, line 899 |
| Payment of another network accepted | `oddDescription(another network)`, line 827 |
| Shared address of another network in a payment accepted | **not caught** |
| Co-signer of another network accepted | `cosignerRefused(another network)`, line 409 |
| SLH-DSA co-signer accepted | `cosignerRefused(SLH-DSA)`, line 409 |
| Payee refusals of the gate dropped | `payeeRefused(network)`, line 574 |
| Changed recipient ignored | `signedFileIsAnother`, line 762 |
| Changed amount ignored | `recheckFindsAnother`, line 676 |
| Changed coin amount ignored | `fileRefused(changed coin amount)`, line 899 |
| Changed expiry ignored | `fileRefused(another expiry)`, line 899 |
| Changed branch ID ignored | **not caught** |
| Changed change mark ignored | **not caught** |
| Combined file not compared with the open one | **not caught** (its test case also differs in the signers) |
| Text of the first file kept after combine | `combineAndSend`, arguments of finalize |
| `amounts` of the first file kept after combine | **not caught** |
| Expiry off by one, Sign | `expiry`, line 688 |
| Expiry off by one, Send | `expiry`, line 695 |
| Expiry 0 not shown as "never expires" | `expiry`, text of `lblExpiry` |
| Blocks left and "EXPIRED" not shown | `newPayment` and others, line 1262 |
| Sign enabled while a call is running | `oneThingAtATime`, line 997 |
| `recheck` ignored by Sign | **not caught** |
| Send without the confirmation | `combineAndSend`, count of finalize |
| Second check after the confirmation dropped | **not caught** |
| Node's other shared address accepted | `createNodeAnswersAnotherAddress`, line 364 |
| Node's other co-signers accepted | `createNodeAnswersAnotherAddress`, line 373 |
| Address of the account file not recomputed | `accountFileRefused(k changed)`, line 274 |
| Account file with k above 5 accepted | **not caught** |
| Account file with k as text accepted | **not caught** |
| Account file size limit raised to 64 MiB | **not caught** |
| Source of a new payment not compared | **not caught** |
| Any amount accepted when the fee is taken from it | **not caught** |
| Sum of inputs, sum of outputs not bounded (two faults) | **not caught** (both) |
| Node amount truncated, not rounded | **not caught** |
| Written file not read back | **not caught** |
| Payment text written to the log | `cleanup`, line 209 |

## Done

- Qt 6.4.2 from apt. `multisig_test` builds and passes: 126 passed, 0 failed.
- The full wallet (`yecwallet`) and all seven test programs build here; `ctest` passes 7 of 7.
- Own probes, all as they should be: 75 rows of `pq_multisig_static.json` (`policies` on three networks, `records`,
  `invalid_addresses`); eleven wrong forms of `amounts`, Sign off and no call each time; negative, huge, text and null
  values in fee, inputs, outputs, expiry, vout and have, all refused; zero-width, right-to-left, Cyrillic and NUL
  characters in addresses, all refused; the payment file deleted after opening, no effect on what is signed.
- Secrets: no RPC used returns one, unknown fields are ignored, the screens log nothing, and the clipboard gets only
  addresses and payment text. Files go through `QSaveFile` and are read back.

## Not verified

- No node: every answer is a fixture or made by hand. The fixtures were not compared with a real `pqmultisig_*` answer.
- That the fixtures' descriptions match the bytes of their containers. The wallet does not parse a container, so it trusts
  the node's decode.
- The hook into the main window: that `onConnected()`, `refresh()` and the rescan signals will be called as documented.
- Windows and macOS, the static release Qt, native file dialogs, translations.
- The crash of finding 3 in a release build of the wallet itself; the `-O2` figures are from a small program with the same
  library.
