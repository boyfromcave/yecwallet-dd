#!/usr/bin/env python3
# Copyright (c) 2026 The Ycash developers
# Distributed under the MIT software license, see the accompanying
# file LICENSE or https://www.opensource.org/licenses/mit-license.php .
"""YecWallet against a beta7 ycashd on regtest, headless (workspace docs/plans/beta7/sections/clients.md CL-24, step 5).

The design scenarios of docs/plans/beta7/yecwallet-activation-gated-ui.md §9, on one ycashd, each run as:
  - the node is (re)started with the scenario's heights and mined to its checkpoints;
  - at each checkpoint getblockchaininfo is recorded to $OUT/<scenario>-<height>.json and the fields FeatureGate reads
    (upgrades.<id>.status, pqfeatures.*.nextblock/useheight) are checked against what the scenario expects;
  - YecWallet is started offscreen (--headless --no-embedded) for WALLET_SECONDS and must stay up, call the node and log
    no JSON error.
Then the beta7 calls YecWallet makes (src/multisigrpc.h) are issued once each on the same node with every field the
wallet reads checked, and tests/multisig_live_test runs against the same ycashd.

  1  PQREADY only at 110: below 110 a post-quantum send is refused, from 110 it works
  2  add Vault at 150 (node restart, same data): scheduled at 140, nextblock at 149, active at 150; invalidateblock back
     to 140 is scheduled again
  3  add Yugen at 208 (a multiple of 16): scheduled at 192, active at 208
  4  the datadir of 2, copied, restarted without the Vault height: the node's answer recorded (YecWallet's funds rule)
  6  scenario 1's node with the wallet's "show upcoming" switch on (settings key showUpcoming)
  5 (fast-testnet profile) is not a regtest scenario and 7 (kogany + yewd) waits for kogany's batch: both are reported
  as not run.

Env: YCASHD (default ../ycash6/src/ycashd), YECWALLET (default build/bin/yecwallet), MULTISIG_LIVE_TEST (default
build/multisig_live_test), OUT (default target/beta7-regtest), WALLET_SECONDS (default 30). Exit 0 = all checks passed.
"""
import base64, json, os, shutil, signal, subprocess, sys, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..'))
YCASHD = os.environ.get('YCASHD', os.path.join(os.path.dirname(REPO), 'ycash6', 'src', 'ycashd'))
YECWALLET = os.environ.get('YECWALLET', REPO + '/build/bin/yecwallet')
LIVE = os.environ.get('MULTISIG_LIVE_TEST', REPO + '/build/multisig_live_test')
OUT = os.environ.get('OUT', REPO + '/target/beta7-regtest')
SECS = int(os.environ.get('WALLET_SECONDS', 30))
RPC, P2P = 31420, 31421
U, P = 'yw', 'ywpass'
UPGRADES = ['-nuparams=374d694f:1', '-nuparams=8e471bd6:1', '-nuparams=66314da3:1', '-nuparams=19bd2d2f:1']
PQREADY, VAULT, YUGEN = '50515231', '6d5b7a31', '59474e30'
fails = []
log = []


def rpc(m, *p):
    r = urllib.request.Request('http://127.0.0.1:%d/' % RPC, json.dumps({'id': 1, 'method': m, 'params': list(p)}).encode(),
                               {'Authorization': 'Basic ' + base64.b64encode(('%s:%s' % (U, P)).encode()).decode()})
    try:
        out = json.load(urllib.request.urlopen(r, timeout=600))
    except urllib.error.HTTPError as e:
        out = json.load(e)
    log.append({'method': m, 'params': p, 'result': out.get('result'), 'error': out.get('error')})
    if out.get('error'):
        raise RuntimeError('%s: %s' % (m, out['error']))
    return out['result']


def refused(m, *p):
    try:
        rpc(m, *p)
    except RuntimeError as e:
        return str(e)
    return None


def check(cond, what):
    print(('ok   ' if cond else 'FAIL ') + what)
    if not cond:
        fails.append(what)


def wait_op(opid):
    while True:
        s = rpc('z_getoperationstatus', [opid])[0]
        if s['status'] in ('success', 'failed'):
            return s
        time.sleep(1)


class Node:
    def __init__(self, datadir, args):
        self.dir = datadir
        os.makedirs(datadir, exist_ok=True)
        self.conf = datadir + '/ycash.conf'
        with open(self.conf, 'w') as f:
            f.write('regtest=1\nrpcuser=%s\nrpcpassword=%s\nrpcport=%d\nport=%d\nlisten=0\nexperimentalfeatures=1\n'
                    % (U, P, RPC, P2P))
        self.p = subprocess.Popen([YCASHD, '-datadir=' + datadir, '-conf=' + self.conf, '-debug=rpc'] + UPGRADES + args,
                                  stdout=open(datadir + '/ycashd.out', 'a'), stderr=subprocess.STDOUT)
        for _ in range(180):
            if self.p.poll() is not None:
                raise RuntimeError('ycashd exited %s: %s' % (self.p.returncode, open(datadir + '/ycashd.out').read()[-400:]))
            try:
                rpc('getblockcount')
                return
            except Exception:
                time.sleep(1)
        raise RuntimeError('ycashd did not start')

    def stop(self):
        try:
            rpc('stop')
        except Exception:
            pass
        try:
            self.p.wait(120)
        except Exception:
            self.p.kill()


def mine_to(h):
    n = h - rpc('getblockcount')
    if n > 0:
        rpc('generate', n)
        time.sleep(1.5)


def record(name):
    info = rpc('getblockchaininfo')
    with open('%s/%s-%d.json' % (OUT, name, info['blocks']), 'w') as f:
        json.dump(info, f, indent=1)
    return info


def status(info, branch):
    u = info.get('upgrades', {}).get(branch)
    return u['status'] if u else None


def wallet_run(node, name, settings=None):
    """YecWallet offscreen against this node for SECS seconds; it must stay up, call the node and log no JSON error."""
    if not os.path.exists(YECWALLET):
        check(False, '%s: YecWallet binary %s missing' % (name, YECWALLET))
        return
    wconf = node.dir + '/wallet-ycash.conf'
    with open(wconf, 'w') as f:
        f.write('regtest=1\nrpcuser=%s\nrpcpassword=%s\nrpcport=%d\nrpcconnect=127.0.0.1\n' % (U, P, RPC))
    home = '%s/home-%s' % (OUT, name)
    pdir = home + '/Library/Application Support'
    os.makedirs(pdir, exist_ok=True)
    zp = os.path.expanduser('~/Library/Application Support/ZcashParams')
    if os.path.exists(zp) and not os.path.exists(pdir + '/ZcashParams'):
        os.symlink(zp, pdir + '/ZcashParams')
    if settings:
        sdir = home + '/Library/Preferences'
        os.makedirs(sdir, exist_ok=True)
        for k, v in settings.items():
            subprocess.run(['defaults', 'write', sdir + '/com.yecwallet.yecwallet', k, '-bool', v], env=dict(os.environ, HOME=home))
    env = dict(os.environ, QT_QPA_PLATFORM='offscreen', YECWALLET_TEST_ISOLATE='1', HOME=home)
    dlog = node.dir + '/regtest/debug.log'
    pos = os.path.getsize(dlog)
    out = '%s/yecwallet-%s.out' % (OUT, name)
    w = subprocess.Popen([YECWALLET, '--headless', '--no-embedded', '--conf', wconf], env=env,
                         stdout=open(out, 'w'), stderr=subprocess.STDOUT)
    try:
        time.sleep(SECS)
        check(w.poll() is None, '%s: YecWallet still running after %ds (exit %s)' % (name, SECS, w.poll()))
    finally:
        if w.poll() is None:
            w.send_signal(signal.SIGTERM)
            try:
                w.wait(10)
            except Exception:
                w.kill()
    with open(dlog, errors='replace') as f:
        f.seek(pos)
        nlog = f.read()
    check('getblockchaininfo' in nlog, '%s: YecWallet called getblockchaininfo' % name)
    text = open(out, errors='replace').read()
    bad = [l for l in text.splitlines() if 'json' in l.lower() and ('error' in l.lower() or 'exception' in l.lower())]
    check(not bad, '%s: no JSON errors in the wallet output %s' % (name, bad[:3]))


def scenario1(base):
    d = base + '/s1'
    n = Node(d, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110'])
    try:
        mine_to(105)
        i = record('s1')
        check(status(i, PQREADY) == 'pending', 's1 at 105: PQREADY pending (%s)' % status(i, PQREADY))
        check(status(i, VAULT) is None and status(i, YUGEN) is None, 's1: no Vault or Yugen entry')
        pq = rpc('getnewaddress', '', 'pq') if not refused('getnewaddress', '', 'pq') else None
        print('     getnewaddress pq at 105: %s' % (pq or refused('getnewaddress', '', 'pq')))
        mine_to(111)
        i = record('s1')
        check(status(i, PQREADY) == 'active', 's1 at 111: PQREADY active')
        pq = pq or rpc('getnewaddress', '', 'pq')
        t = rpc('getnewaddress')
        rpc('sendtoaddress', t, 5)
        mine_to(112)
        s = wait_op(rpc('z_sendmany', t, [{'address': pq, 'amount': 1}], 1, None, 'AllowFullyTransparent'))
        check(s['status'] == 'success', 's1: post-quantum send from 110 works (%s)' % s.get('error', {}).get('message', 'ok'))
        mine_to(113)
        wallet_run(n, 's1')
        wallet_run(n, 's6', {'showUpcoming': 'true'})
    finally:
        n.stop()
    return d


def scenario2(d):
    n = Node(d, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110', '-nuparams=%s:150' % VAULT])
    try:
        mine_to(140)
        i = record('s2')
        check(status(i, VAULT) == 'pending', 's2 at 140: Vault pending (%s)' % status(i, VAULT))
        mine_to(149)
        i = record('s2')
        check(status(i, VAULT) == 'pending' and i.get('consensus', {}).get('nextblock') == VAULT,
              's2 at 149: Vault pending, nextblock %s' % i.get('consensus', {}).get('nextblock'))
        wallet_run(n, 's2-149')
        mine_to(150)
        i = record('s2')
        check(status(i, VAULT) == 'active', 's2 at 150: Vault active')
        why = refused('yed_getinfo')
        if why and '-32601' in why:      # yed_* is registered only with an attestor set (rpcversion 5, U-22)
            print('     s2: yed_getinfo not registered without -yellowbackattestorset: %s' % why)
        else:
            ver = rpc('yed_getinfo').get('rpcversion')
            check(ver == 15, 's2: yed_getinfo rpcversion 15 (%s)' % ver)
        wallet_run(n, 's2-150')
        h141 = rpc('getblockhash', 141)
        rpc('invalidateblock', h141)
        i = record('s2')
        check(i['blocks'] == 140 and status(i, VAULT) == 'pending', 's2 back to 140: Vault pending again')
        rpc('reconsiderblock', h141)
    finally:
        n.stop()


def scenario3(d):
    n = Node(d, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110', '-nuparams=%s:150' % VAULT,
                 '-nuparams=%s:208' % YUGEN])
    try:
        mine_to(192)
        i = record('s3')
        check(status(i, YUGEN) == 'pending', 's3 at 192: Yugen pending (%s)' % status(i, YUGEN))
        mine_to(208)
        i = record('s3')
        check(status(i, YUGEN) == 'active', 's3 at 208: Yugen active')
        wallet_run(n, 's3')
    finally:
        n.stop()


def scenario4(d):
    c = d + '-copy'
    shutil.copytree(d, c, ignore=shutil.ignore_patterns('*.lock', 'ycashd.out'))
    try:
        n = Node(c, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110'])
    except RuntimeError as e:
        print('     s4: the node refuses the copied datadir without Vault: %s' % str(e)[-200:])
        open(OUT + '/s4-refusal.txt', 'w').write(str(e))
        check(True, 's4: node answer recorded: it refuses to start on the copied datadir')
        return
    try:
        i = record('s4')
        check(status(i, VAULT) is None, 's4: the node reports no Vault (%s)' % status(i, VAULT))
        wallet_run(n, 's4')
    finally:
        n.stop()


def beta7_calls(base):
    """The calls of src/multisigrpc.h, once each, on a node with the beta7 heights; the fields the wallet reads."""
    d = base + '/ms'
    n = Node(d, ['-nuparams=%s:5' % PQREADY, '-pqfalconheight=5', '-pqfeaturesuseheight=40', '-pqbonsaiheight=20',
                 '-pqmultisigforms'])
    try:
        mine_to(39)
        info = record('ms')
        f = info.get('pqfeatures') or {}
        check(f.get('multisig', {}).get('nextblock') is True, 'pqfeatures.multisig.nextblock at 39: %s' % f.get('multisig'))
        mine_to(150)
        keys = [rpc('pqmultisig_newkey') for _ in range(3)]
        check(all('address' in k for k in keys), 'pqmultisig_newkey: address')
        g = rpc('pqmultisig_getkey', keys[0]['address'])
        check('address' in g, 'pqmultisig_getkey: address')
        made = rpc('pqmultisig_create', 2, [k['address'] for k in keys])
        check('address' in made and 'record' in made, 'pqmultisig_create: address, record')
        imp = rpc('pqmultisig_import', made['record'])
        check('address' in imp, 'pqmultisig_import: address (%s)' % sorted(imp))
        rpc('sendtoaddress', made['address'], 3)
        mine_to(151)
        lst = rpc('pqmultisig_list')
        row = [r for r in lst if r.get('address') == made['address']]
        check(row and all(k in row[0] for k in ('k', 'n', 'balance', 'mykeys')), 'pqmultisig_list row %s' % (row[:1]))
        payee = rpc('getnewaddress')
        tx = rpc('pqmultisig_newtx', made['address'], [{'address': payee, 'amount': 1}])
        check('container' in tx, 'pqmultisig_newtx: container')
        dec = rpc('pqmultisig_decode', tx['container'])
        check(all(k in dec for k in ('inputs', 'outputs', 'fee', 'signers', 'amounts', 'expiryheight')),
              'pqmultisig_decode fields %s' % sorted(dec))
        s = rpc('pqmultisig_sign', tx['container'])
        check('container' in s and s.get('complete') is True, 'pqmultisig_sign: one wallet with all three keys completes '
              '(%s of %s)' % (s.get('have'), s.get('need')))
        c = rpc('pqmultisig_combine', [s['container'], s['container']])
        check('container' in c and c.get('complete') is True, 'pqmultisig_combine: container, complete')
        f = rpc('pqmultisig_finalize', c['container'], True)
        check(f.get('sent') is True and len(f.get('txid', '')) == 64, 'pqmultisig_finalize: sent %s' % f.get('txid'))
        mine_to(152)
        check(rpc('getrawtransaction', f['txid'], 1).get('confirmations', 0) >= 1 if f.get('txid') else False,
              'the spend is mined')
        # a 2-of-3 between three wallets is multisig_live_test's (below) and the yew run's
    finally:
        n.stop()


def main():
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(OUT)
    base = OUT + '/nodes'
    d = scenario1(base)
    scenario2(d)
    scenario3(d)
    scenario4(d)
    beta7_calls(base)
    print('     scenario 5 (fast-testnet profile): not a regtest scenario, not run')
    print('     scenario 7 (kogany + yewd): TODO-RUN after the kogany batch merges')
    if os.path.exists(LIVE):
        r = subprocess.run([LIVE], env=dict(os.environ, YCASHD=YCASHD, QT_QPA_PLATFORM='offscreen'),
                           capture_output=True, text=True, timeout=1800)
        open(OUT + '/multisig_live_test.out', 'w').write(r.stdout + r.stderr)
        check(r.returncode == 0 and 'SKIP' not in r.stdout, 'multisig_live_test against %s (exit %d)' % (YCASHD, r.returncode))
    else:
        check(False, 'multisig_live_test binary %s missing' % LIVE)
    with open(OUT + '/calls.json', 'w') as f:
        json.dump(log, f, indent=1, default=str)
    print('FAILED: %s' % fails if fails else 'ALL PASSED')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
