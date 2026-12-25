# Fixtures of `tests/multisig_test.cpp`

One file per answer of the `pqmultisig_*` RPCs, written from the contract (workspace
`docs/plans/yellowback-pq-multisig-spec.md` 4.3), not recorded from a node: no node line has the RPCs yet.
CL-24 of the beta7 plan replaces them by recorded answers.

- `<call>.json`: the result. `decode-<name>.json` is the answer for the container `<name>` of `containers.json`.
- `vectors.json`: the policies, records and invalid addresses of `pq_multisig_static.json`, copied from the workspace.
- `error-<name>.json`: the `error` object of a refusal.
- Network regtest, a 2-of-3 of the public test keys of `pq_multisig_static.json`. The containers are real:
  made and signed with the workspace's `scripts/pq_multisig.py`. "This wallet" holds the first key.
- No file holds a secret: `pubkey`, `keyhash` and `policyhash` are public.
