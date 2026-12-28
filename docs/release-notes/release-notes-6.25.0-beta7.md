# YecWallet v6.25.0-beta7 (PQREADY)

The YecWallet release of the PQREADY line that bundles the newest node: **ycashd v6.25.0-beta7**
from [boyfromcave/ycash6](https://github.com/boyfromcave/ycash6/releases/tag/v6.25.0-beta7) and,
beside it, the Yugen helpers from the same verified package (`yugen-leafverify`, `yugen-sendbuild`,
`yewd-yugen`, and `b2verify`, System B's bundle verifier), so it needs no separate node.

**Pre-release, for testing.** Mainnet and the normal testnet have no PQREADY, Vault, Yugen or
Bonsai height; Sapling is safe to use today. PQREADY, the vault upgrade, Yugen and Yellowback are
proposed, not adopted by the Ycash Foundation, and not audited; expect breaking changes between
pre-releases.

## Before you start

- **Install this release before you update a node it runs.** YecWallet v6.25.0-beta6 accepts
  Yellowback RPC version 14 at most and turns the Yellowback tab off against a 6.25.0-beta7 node.
- **The node is inside.** The package starts its bundled ycashd v6.25.0-beta7 with the Yugen
  helpers, as v6.25.0-beta6 did. On the fast testnet, upgrade before block 543,209: from that tip
  the fast testnet requires peer protocol version 270400, which this node advertises, and nodes
  older than beta7 are disconnected. Mainnet, the normal testnet and regtest are unchanged.
- **Your own node instead** (`--no-embedded`): the Yellowback tab accepts Yellowback RPC version 9
  to 15; ycash6 6.25.0-beta7 says **15** (no `yed_*` shape change since 11).
- **Check the download first** (below), then open it.

## What is new since v6.25.0-beta6

- **The bundled node is ycashd v6.25.0-beta7**: shared post-quantum signatures, Falcon multisig
  and Bonsai addresses on the fast testnet (in blocks from 510,400, used by wallets and relay from
  543,210), and the rename of Sapling withdraw-only to Sapling no-deposit. The node's own notes
  list them.
- **Yellowback RPC version 15** is accepted (the handshake window is 9 to 15), and the wallet reads
  the node's `getblockchaininfo.pqfeatures` to decide which of shared signatures, shared addresses
  and Bonsai the next block allows (yecwallet-dd #44).
- **Shared addresses (k of n)** (yecwallet-dd #42, #45): a tab to make a k-of-n Falcon address,
  load its account file, pay, co-sign, combine and send. It is shown once the network has the
  feature, or when the wallet has a shared account. The Balance tab lists coins on shared
  addresses apart from the spendable total.
- **Send, Max and Shield from a post-quantum address** (yecwallet-dd #43): the Send tab and the
  Balance tab move coins from an `sqf`/`sqs` (`tqf`/`tqs`, `rqf`/`rqs`) address; the node sets the
  fee. Shield is two confirmed steps (mining rewards, then the other coins). The Receive tab offers
  a Post-quantum type once the network has PQREADY.
- **Bonsai addresses** (`sqb`/`tqb`/`rqb`, test networks only; yecwallet-dd #44): a Bonsai tab,
  shown while the node reports Bonsai on, makes a Bonsai address to receive to and shows each key's
  signatures used of its limit, with a warning from half. Bonsai coins appear in balances and
  history; this wallet pays a Bonsai address only when the node reports Bonsai on.
- **The wallet shows only what the connected network has** (yecwallet-dd #37): the Yellowback tab,
  the YED rows and Yugen appear by the network's upgrade heights and follow the node without a
  restart; an amount the node cannot report is shown as "last seen … at height …", never as 0.
- **Sapling no-deposit**: from the height at which Sapling takes no more funds (fast testnet only),
  the wallet no longer offers "shield into Sapling", and Auto-shield leaves the change transparent
  and says so once. When the node refuses a deposit into Sapling, the wallet shows the node's reason,
  which names "Sapling no longer accepts new funds" (ycash6 #300, yecwallet-dd #50).
- **Node errors are shown in the node's words** (yecwallet-dd #47), not as "Unknown error".

## Downloads

| Platform | File |
|---|---|
| macOS, Apple silicon | `macos-arm64-yecwallet-v6.25.0-beta7.dmg` |
| macOS, Intel | `macos-x86_64-yecwallet-v6.25.0-beta7.dmg` (best effort: may be missing) |
| Linux x86_64 | `linux-x86_64-yecwallet-v6.25.0-beta7.tar.gz` (best effort: may be missing) |

There is no Windows package on this line: ycash6 publishes no Windows Yugen build.

This GitHub releases page is the only official channel. Check a download against `SHA256SUMS` and
its signatures before you run it:

    shasum -a 256 -c --ignore-missing SHA256SUMS      # Linux: sha256sum -c --ignore-missing SHA256SUMS
    minisign -Vm SHA256SUMS -P RWQYr5PFpiPJAigk86vf89bPYrJCXj5tskgRAPRYFsEXyciZo8dveOGQ
    cosign verify-blob --bundle SHA256SUMS.cosign.bundle \
      --certificate-identity https://github.com/boyfromcave/yecwallet-dd/.github/workflows/yecwallet-release.yml@refs/tags/v6.25.0-beta7 \
      --certificate-oidc-issuer https://token.actions.githubusercontent.com SHA256SUMS

## macOS: the first start shows a warning

The app is not signed with an Apple Developer ID and not notarized, so macOS warns on first open:
*"yecwallet" Not Opened — Apple could not verify "yecwallet" is free of malware…*. After checking
the download:

1. Click **Done** (not Move to Trash).
2. Open **System Settings → Privacy & Security**, scroll to **Security**, and click
   **Open Anyway** next to *"yecwallet" was blocked to protect your Mac*. Confirm with your
   password or Touch ID, then click **Open Anyway** once more.

Right-click → Open no longer skips this on current macOS. Alternatively, in Terminal:
`xattr -dr com.apple.quarantine /Applications/yecwallet.app`. Macs managed by an organization may
block the app with no override. The full guide is
[docs/install-macos.md](https://github.com/boyfromcave/yecwallet-dd/blob/upgrade/pqready/docs/install-macos.md).

## Known limitations

- **The node's known limits apply.** See the
  [ycash6 v6.25.0-beta7 release notes](https://github.com/boyfromcave/ycash6/releases/tag/v6.25.0-beta7).
- **Bonsai coins are shown, not spent**: this wallet receives to a Bonsai address but does not
  spend from one.
- **The wallet's own Yugen screens are still partial** (docs/yugen.md, open UX items): no Yugen
  receive address in the Receive tab, the confirm dialog does not show the Yugen transfer fee, and
  a Yugen deposit is not labelled as one in Transactions.
- **Only the Apple silicon package is required for a release.** The Intel macOS and Linux
  packages are built on a best-effort basis and may be missing.
