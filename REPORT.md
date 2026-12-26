CHANGES NEEDED

Review of PR 44 (boyfromcave/yecwallet-dd), head 781d9c69aaee2551d36c46b424a887f7c5dd4756, base origin/upgrade/pqready (593d383).

## Blocking finding

1. A mainnet Bonsai address is classified as an ordinary transparent address (src/settings.cpp).
   The PR adds isBonsaiAddress() to Settings::isValidAddress(). Settings::isTAddress() is
   "isValidAddress && !isPQTAddress && startsWith('s')", and it was not updated. So every `sqb...` string
   now passes isTAddress(). `tqb...` and `rqb...` do not, which makes the networks inconsistent. Before this PR, `sqb...` was not a
   valid address at all. I confirmed it in the built bonsai_test with a temporary probe, since reverted:
     sqb2eq4ebJfMmF1dtsV1xs7uoAmpzqArUm4cJ5ukL8HwmQomC7b2y  isT=1 isBonsai=1 isValid=1
     tqb2eb2mebpRryh4DUDv4vNjJzKye9rw8xmDsh6htRk8uvvjg4aA5  isT=0 isBonsai=1 isValid=1
   Reachable effects on mainnet: YellowbackController::yecBalance() and confirmedYecIn() count Bonsai coins as
   mint funds. transparentAddresses() offers a Bonsai address as a transparent source. The claim recipient check
   in yellowbacktab.cpp (`!Settings::isTAddress(to)`) accepts a Bonsai address as "a transparent address of this wallet".
   The fee, auto-shield and confirm-dialog paths in sendtab.cpp (lines 323, 555, 669) also treat it as transparent.
   The PR patches some isTAddress callers with `&& !isBonsaiAddress` (updateTAddrCombo) but leaves these ones.
   Fix: exclude Bonsai inside isTAddress itself, and add a test that isTAddress is false for the vectors on all three networks.

## Other findings

2. Bonsai recognition checks only the shape (`^[str]qb` + 50 base58 characters), with no version or checksum check.
   The vectors' own `unknown-version` (sqb4baEt3...) and `bad-checksum` (sqb2eq4...b22) cases are
   classified as Bonsai and as valid addresses. bonsai_test skips exactly those reasons instead of asserting them.
   multisig.cpp already has decodeAddress(), which checks the checksum and the 3-byte versions (4ddc8c / 4f64a1 / 4c5477).
   Using it would make recognition match the node's prefixes exactly. Not a crash, but the wallet labels a
   non-Bonsai string "(Bonsai)" and lets it through isValidAddress. The node refuses it later.
3. Controller::refreshAddresses puts Bonsai addresses into the t-address list (getAllTAddresses). Callers that do not filter
   (ViewAllAddresses; YellowbackController::transparentAddresses with finding 1; getDefaultTAddress, currently unused)
   therefore see them as transparent addresses.
4. The rpcversion gate (check 1) is correct. RPC_VERSION 15 and MIN_RPC_VERSION 9 were already set in the base (#41). This PR does
   not change them. YellowbackController refuses version < 9, version > 15 and a missing value (-1), and it names the range. The contract copy
   docs/yellowback-rpc-contract.json says rpcversion 15, and docs/yellowback.md says "9 to 15, any other version disables the tab".
   bonsai_test checks 9..15 accepted, 8 and 16 refused. No fault found.
5. pqfeatures parsing (check 2) holds up. The reader is the lenient one already in the base (member/intOf/boolOf). A missing pqfeatures,
   a non-object, a missing feature, a non-boolean nextblock or a non-integer height all count as absent or NotSet, and none of them crashes.
   The new FeatureGate::pqFeaturesText() returns empty only while all three features are Unknown. After one reply it says "off"
   for features the node does not report, for example a pre-15 node. That is acceptable, not a wrong display.
   Minor: nextblock=false with a height at or below the tip shows a "probably passed" countdown, as for the other gated features.
6. The gitleaks allow (check 4) is scoped exactly. I ran gitleaks 8.30.1 (the version and SHA-256 pinned in secops.yml) over
   origin/upgrade/pqready..781d9c6. With .gitleaksignore: no leaks. Without it: exactly 6 findings, the generic-api-key
   matches on lines 15, 32, 49, 66, 83 and 100 of tests/data/pq_bonsai_vectors.json. They are the six "keyhash" fields (public key hashes).
   The 6 new fingerprints match them one-to-one and pin commit 7ec8843, so they cover nothing else. The file also holds "seed" and
   "walletSeed" test values derived from the public 000102...1f vector seed. Gitleaks does not flag them and the allow does not cover them.
   Note: the fingerprints pin commit 7ec8843, so a rebase or squash before merge changes the hashes, and the gitleaks check then fails again.
7. Bonsai addresses are kept out of spending: the Send-from combo, doSendTxValidations, the balances context menu and double-click all exclude them.
   addressFromAddressLabel strips the " (Bonsai)" display suffix. Sending to a Bonsai address goes through FeatureGate::refusalFor (BONSAI).

## What I ran

- git fetch origin pull/44/head upgrade/pqready; checked out 781d9c6; reviewed the whole diff against the base.
- Installed Ubuntu Qt 6.4.2 (qt6-base-dev, qt6-websockets-dev, qt6-tools-dev) with apt. CI uses Qt 6.5.
- cmake -DCMAKE_BUILD_TYPE=Release and make: the app and all test targets built without errors.
- QT_QPA_PLATFORM=offscreen ctest: 9/9 passed (yellowback, nodecompat, nodedatacheck, connection, featuregate,
  hideinactive, multisig, pqspend, bonsai_test).
- A temporary qWarning probe in bonsai_test confirmed finding 1 (reverted; no source changes are committed).
- gitleaks 8.30.1 git scan over the PR range, with and without .gitleaksignore (finding 6).
