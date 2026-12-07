# YecWallet v6.24.1-beta6 (Yugen)

The YecWallet release of the Yugen line that bundles the newest node: **ycashd v6.24.1-beta6**
(commit `0aaa8211b`) from
[boyfromcave/ycash6](https://github.com/boyfromcave/ycash6/releases/tag/v6.24.1-beta6) and, beside
it, the Yugen helpers from the same verified package (`yugen-leafverify`, `yugen-sendbuild`,
`yewd-yugen`, and `b2verify`, System B's bundle verifier), so it needs no separate node.
YecWallet skips 6.23.0-beta5 and 6.24.0-beta6: this release follows v6.23.0-beta4.

**Pre-release, for testing.** Yugen is active on the fast testnet (testnet-yb-fast, from height
513,488) and wherever you set it (regtest, devnets). Mainnet and the normal testnet have no Yugen or
vault upgrade height; there the bundled node follows the rules of the 6.22 line. Yugen, the vault
upgrade and Yellowback are proposed, not adopted by the Ycash Foundation, and not audited; expect
breaking changes between pre-releases.

## Before you start

- **The node is inside.** The package starts its bundled ycashd v6.24.1-beta6 with
  `-yugenverifier`, `-yugenbuilder` and `-yugenprover` pointing at the bundled helpers (a flag your
  `ycash.conf` already sets is left to it). The first start downloads and checks the chain, which
  takes a while.
- **On the fast testnet** the node verifies Yugen bundles with System B and does not start without
  its verifying plan, a separate download of about 6.9 GB (see the
  [ycash6 v6.24.1-beta6 notes](https://github.com/boyfromcave/ycash6/releases/tag/v6.24.1-beta6)).
  Put `yugenbplan=<the plan directory>` in `ycash.conf`; the wallet then passes the bundled
  `b2verify` as `-yugenb2verify`. Mainnet and the normal testnet need neither.
  For bundler-first Yugen sends there, add `yugenbundler=https://fastnet-bundler.ycash.team/wallet`
  (the fast testnet's public bundler); without it a Yugen send is broadcast as a single leaf.
- **Your own node instead** (`--no-embedded` with its `ycash.conf`): ycash6 6.23.x or later for
  Yugen, or a ycashd of the vault upgrade (ycash6 6.22.0-beta2 or later, ycash-dd's `upgrade/vault`)
  without Yugen. The Yellowback tab accepts Yellowback RPC version 9 to 13; this node says **13**
  (no `yed_*` shape change since 11).
- **Check the download first** (below), then open it.

## What is new since v6.23.0-beta4

- **The bundled node is ycashd v6.24.1-beta6**, with everything ycash6 added in 6.23.0-beta5,
  6.24.0-beta6 and 6.24.1-beta6: Yugen on the fast testnet, free movement out of the Yugen pool,
  bundler-first Yugen sends, and the bundle proof storage fix. The node's own notes list them.
- **Yugen balance in Balances.** The shielded line reads "*Sapling* + Yugen *amount*", adds
  "(outgoing pending *amount*)" while a Yugen send is being bundled or is not yet mined, and its
  tooltip shows each part.
- **Yellowback RPC version 13** is accepted (the handshake window is 9 to 13).
- **`b2verify` is bundled** and passed to the node when `ycash.conf` names the verifying plan.

Everything in v6.23.0-beta4 stays: the **Yellowback** tab for Ycash Yellowback (YED), Yugen and
post-quantum recipients in Send, and pending `z_sendmany` operations in Send.

## Downloads

| Platform | File |
|---|---|
| macOS, Apple silicon | `macos-arm64-yecwallet-v6.24.1-beta6.dmg` |
| macOS, Intel | `macos-x86_64-yecwallet-v6.24.1-beta6.dmg` (best effort: may be missing) |
| Linux x86_64 | `linux-x86_64-yecwallet-v6.24.1-beta6.tar.gz` (best effort: may be missing) |

There is no Windows package on this line: ycash6 publishes no Windows Yugen build.

This GitHub releases page is the only official channel. Check a download against `SHA256SUMS` and
its signatures before you run it:

    shasum -a 256 -c --ignore-missing SHA256SUMS      # Linux: sha256sum -c --ignore-missing SHA256SUMS
    minisign -Vm SHA256SUMS -P RWQYr5PFpiPJAigk86vf89bPYrJCXj5tskgRAPRYFsEXyciZo8dveOGQ
    cosign verify-blob --bundle SHA256SUMS.cosign.bundle \
      --certificate-identity https://github.com/boyfromcave/yecwallet-dd/.github/workflows/yecwallet-release.yml@refs/tags/v6.24.1-beta6 \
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
[docs/install-macos.md](https://github.com/boyfromcave/yecwallet-dd/blob/upgrade/yugen/docs/install-macos.md).

## Known limitations

- **The node's known limits apply**, among them: a deposit mined inside a bundle is not shown in
  the balance; the packaged wallet engine reaches the Yugen mailbox hosts over HTTP only, so
  receiving Yugen transfers on the fast testnet needs a local HTTPS forwarder. See the
  [ycash6 v6.24.1-beta6 release notes](https://github.com/boyfromcave/ycash6/releases/tag/v6.24.1-beta6).
- **The wallet's own Yugen screens are still partial** (docs/yugen.md, open UX items): no Yugen
  receive address in the Receive tab, the confirm dialog does not show the Yugen transfer fee, and
  a Yugen deposit is not labelled as one in Transactions.
- **The Yellowback tab is off on the fast testnet in this train**: it has no YED attestor set, so
  the node offers no `yed_*` calls and the tab says so.
- **No Apple Developer ID signature and no notarization.** Every macOS binary is ad-hoc signed,
  which Apple silicon requires and which says nothing about who built it; `SHA256SUMS` and its
  minisign and cosign signatures are the trust anchor.
- **Only the Apple silicon package is required for a release.** The Intel macOS and Linux
  packages are built on a best-effort basis and may be missing.
