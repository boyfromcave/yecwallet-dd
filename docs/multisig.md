# Shared addresses (k of n) in YecWallet

Coins of a shared address (`sqk...`, on the test networks `tqk...` and `rqk...`) move only when k of its n key
holders sign. The contract is the workspace's `docs/plans/yellowback-pq-multisig-spec.md`, sections 4.1 to 4.5. The
wallet does everything through the node's `pqmultisig_*` RPCs and holds no key itself.

| File | What it is |
|---|---|
| `src/multisigrpc.h` | Names of the RPCs, their fields, limits |
| `src/multisig.{h,cpp}` | Checks and texts: amounts, addresses, account file, description of a payment, errors in plain words; the calls |
| `src/multisigtab.{h,cpp}`, `src/multisigcreate.ui`, `src/multisigspend.ui` | The screens |
| `tests/multisig_test.cpp`, `tests/data/multisig/` | Offline tests and their answers of the node |

## Steps

1. **Make.** Choose n (2 to 16) and k (at most 5). "My key" makes a new key in the node's wallet and shows its `sqf...`
   address. Add the addresses of the others: paste, type (a hand scanner types too), or load a text file. The wallet
   computes the shared address itself and refuses a different answer of the node. The address is shown only after the
   account file is written, read back, and the node has the address.
2. **Load an account file.** The file is checked and its address computed again. The node is asked for each key whether
   it holds it. Without one the address can be added as watch only.
3. **Pay.** Recipients, amounts and the time to sign (4 to 34,560 blocks, 1,152 by default). The node sets the fee. The
   payment that comes back must pay exactly what was entered, with at most one more output, the change. A recipient may be
   the shared address itself, to put many small coins together; the page then lists it as change too. Its fee, change,
   coins and expiry must be the ones that `pqmultisig_newtx` stated, and it must expire no later than asked. The account
   that pays is never replaced by another one when it leaves the list.
4. **Co-sign.** Open the payment file or paste its text. Recipients, change, coins, fee, expiry and signers come from
   `pqmultisig_decode` of that very text. After signing, the new file is decoded again and must describe the same payment.
5. **Combine and send.** Open the files of the others. When k have signed, one of them sends. A file with an invalid
   signature is left out and named, unless it has k valid ones too: then it can be sent. While the node sends, the payment
   cannot be closed. If no clear answer comes (no reply, a new connection, an odd reply), the page says so until a later try
   gives a transaction ID, and asks before the payment is closed.

## When "Sign" is off

No payment is open; the network has no shared addresses yet; the payment has expired; `amounts` is not `"checked"`; the
wallet does not know the shared address, or holds none of its keys, or has signed already; the connection to the node is
new or the node described the payment in another way, and it was not described as before since. Such a payment stays open, so
that its signatures can be saved. The reason stands above the button.

`amounts` that are not checked are a real danger, not a formality: a signature covers only the amount of its own coin, so
false amounts in two sessions can turn coins into a fee. There is no switch to sign anyway.

## What to tell users

- Save the account file. The recovery phrase alone cannot restore a shared address. A backup needs both.
- Losing more than n - k keys is final.
- Compare the shared address with every co-signer in a second way, and make a small test payment to it and from it.
- Do not build on a payment from a shared address before it is confirmed: a co-signer can change its transaction ID.

## Contract points to settle with the node

The contract leaves these open. The wallet reads them as follows until a node answers:

1. `mykeys` of `pqmultisig_import` and `pqmultisig_list` is a list of `sqf...` addresses. Anything else is refused.
2. `network` of `pqmultisig_decode` is `main`, `test` or `regtest`, and `branchid` is text.
3. `pqmultisig_getkey` has no named error for a key that the wallet does not hold. The codes -4, -5 and -8 count as "another
   co-signer". Every other error, and an answer without this very address, count as "not known".
4. `pqmultisig_import` on a locked wallet has no named field for "did not search for keys". The wallet only advises to unlock
   it first.

Also read, and not stated in so many words: `change` of `pqmultisig_newtx` is an amount, 0 without a change output. It is
the output besides the recipients asked for, also when a recipient is the shared address itself. `ismultisigchange` goes by
the address, so it marks such a recipient too; the wallet takes the payment whether or not that recipient is marked.

## Files

- Account file, `.json`: the policy record of the contract, exactly its eight fields, each once. Not secret; it shows who signs together.
- Payment file, `.ypmt`: the container of the contract as base64 text, nothing else.

The screens write nothing to the wallet's log. No RPC they use returns a secret, and fields that the contract does not
name are ignored.

## Tests

```
cmake -S . -B build -G Ninja && ninja -C build multisig_test
QT_QPA_PLATFORM=offscreen ctest --test-dir build -R multisig_test --output-on-failure
```
