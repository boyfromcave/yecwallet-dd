# YecWallet v6.25.0-beta6 (PQREADY)

The YecWallet release of the PQREADY line that bundles the newest node: **ycashd v6.25.0-beta6**
(commit `0378051b2`) from
[boyfromcave/ycash6](https://github.com/boyfromcave/ycash6/releases/tag/v6.25.0-beta6) and, beside
it, the Yugen helpers from the same verified package (`yugen-leafverify`, `yugen-sendbuild`,
`yewd-yugen`, and `b2verify`, System B's bundle verifier), so it needs no separate node.

**Pre-release, for testing.** Network upgrades are now split into three slots, activated in this
order: PQREADY (post-quantum signatures and addresses), then Vault, then Yugen. Mainnet and the
normal testnet have no PQREADY, Vault or Yugen height; Sapling is safe to use today. PQREADY, the
vault upgrade, Yugen and Yellowback are proposed, not adopted by the Ycash Foundation, and not
audited; expect breaking changes between pre-releases.

## Before you start

- **The node is inside.** The package starts its bundled ycashd v6.25.0-beta6 with the Yugen
  helpers, as v6.24.1-beta6 did. On the fast testnet, upgrade before the chain reaches the coinbase
  rule's step 1 (height 527,008): from step 1 the fast testnet requires peer protocol version
  270300, which this node advertises there, and nodes older than 6.25 are disconnected. If your
  node ran an older release past step 1, start it once with `-reindex` after upgrading. Mainnet,
  the normal testnet and regtest are unchanged.
- **Your own node instead** (`--no-embedded`): the Yellowback tab accepts Yellowback RPC version 9
  to 14; ycash6 6.25.x says **14** (no `yed_*` shape change since 11).
- **Check the download first** (below), then open it.

## What is new since v6.24.1-beta6

- **The bundled node is ycashd v6.25.0-beta6**: the PQREADY slot, coinbase to post-quantum
  addresses in two steps (fast testnet: 527,008 and 535,072), and Sapling withdraw-only on the fast
  testnet only (536,224; mainnet has none). The node's own notes list them.
- **Yellowback RPC version 14** is accepted (the handshake window is 9 to 14), with the PQREADY
  labels (yecwallet-dd #29).
- **Sending from a post-quantum address uses the node's fee** (yecwallet-dd #31): the Send tab
  leaves the fee to the node for a post-quantum From address, so the send is no longer refused
  for a too-low fee.

## Downloads

| Platform | File |
|---|---|
| macOS, Apple silicon | `macos-arm64-yecwallet-v6.25.0-beta6.dmg` |
| macOS, Intel | `macos-x86_64-yecwallet-v6.25.0-beta6.dmg` (best effort: may be missing) |
| Linux x86_64 | `linux-x86_64-yecwallet-v6.25.0-beta6.tar.gz` (best effort: may be missing) |

There is no Windows package on this line: ycash6 publishes no Windows Yugen build.

This GitHub releases page is the only official channel. Check a download against `SHA256SUMS` and
its signatures before you run it:

    shasum -a 256 -c --ignore-missing SHA256SUMS      # Linux: sha256sum -c --ignore-missing SHA256SUMS
    minisign -Vm SHA256SUMS -P RWQYr5PFpiPJAigk86vf89bPYrJCXj5tskgRAPRYFsEXyciZo8dveOGQ
    cosign verify-blob --bundle SHA256SUMS.cosign.bundle \
      --certificate-identity https://github.com/boyfromcave/yecwallet-dd/.github/workflows/yecwallet-release.yml@refs/tags/v6.25.0-beta6 \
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
  [ycash6 v6.25.0-beta6 release notes](https://github.com/boyfromcave/ycash6/releases/tag/v6.25.0-beta6).
- **Sending from a post-quantum address on the Balances tab stays blocked** in this release.
- **Fast testnet, from height 536,224 (Sapling withdraw-only): "shield into Sapling" is refused.**
  The bundled node refuses the wallet's shield-into-Sapling action with a message that names the
  rule, until a later YecWallet release changes the action. Your Sapling funds stay safe and
  spendable, and sending from Sapling to Sapling works as before. Mainnet and the normal testnet
  are unchanged.
- **Fast testnet, from height 536,224: turn off Auto-shield.** With **Auto-shield** on (it is off
  by default), a send from a transparent address returns its change into Sapling, and the node
  refuses that send after withdraw-only. Turn Auto-shield off in the settings on the fast testnet
  before 536,224; your funds are not affected, and the send goes through with it off. Mainnet and
  the normal testnet are unchanged.
- **A shielded send made right after a new block can be refused once** with
  `bad-txns-sapling-duplicate-nullifier`. This comes from the upstream node code and is not new in
  this release. Nothing is lost and nothing reaches the network; send again a moment later (a
  second or two) and it succeeds. A fix is planned after this release.
- **The fast-testnet faucet's change for withdraw-only** (ycash-infra #101) is pending.
- **The wallet's own Yugen screens are still partial** (docs/yugen.md, open UX items): no Yugen
  receive address in the Receive tab, the confirm dialog does not show the Yugen transfer fee, and
  a Yugen deposit is not labelled as one in Transactions.
- **The Yellowback tab is off on the fast testnet in this train**: it has no YED attestor set, so
  the node offers no `yed_*` calls and the tab says so.
- **Only the Apple silicon package is required for a release.** The Intel macOS and Linux
  packages are built on a best-effort basis and may be missing.
