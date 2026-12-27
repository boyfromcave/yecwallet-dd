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
  4  the datadir of 2 and 3, copied, restarted without the Vault height: the node's tip, its logged reason and no Vault,
     and YecWallet (the home of s2-150) saving Vault as not set
  6  scenario 1's node with the wallet's "show upcoming" switch on (settings key ui/showUpcoming)
  7  scenarios 1, 2, 3 and 4 again with koganyd + yewd as the node (yewd on the RPC port, koganyd behind it): the same
     checkpoints, the same checks, YecWallet against the pair (gate parity); files k-s<n>-<height>.json
  5 (fast-testnet profile) is not a regtest scenario: the fast testnet's answers are the featuregate_test fixtures.

Before the scenarios each node line is probed on a fresh regtest datadir with an attestor set (yed_* is registered
only with one): ycashd, and koganyd + yewd. Each binary's --version and its commit (yewd's, which --version does not
name, from the clean build tree it sits in), and yed_getinfo.rpcversion,
are written to $OUT/nodes.json and printed to the log; the run refuses to start (exit 2) without a commit and an
rpcversion for every node binary, and rpcversion 15 is a check on both lines.

Build every binary at the tip of the branch under test, fetched first, in a build tree of its own (never an older build
dir): ycashd from ycash6 with its Yugen helpers beside it (make -C src ycashd yugen-helpers: scenario 3 needs
yugen-leafverify), koganyd from kogany (cargo build --release --locked -p kogany --bin koganyd --features
"default-release-binaries ycash yugen"), yewd and yewd-signer from yew (cargo build --release --locked --manifest-path
yewd/Cargo.toml), YecWallet and multisig_live_test from this tree. recorded/EVIDENCE names the commits of the
recorded run.

Env: YCASHD (default ../ycash6/src/ycashd), YECWALLET (default build/bin/yecwallet), MULTISIG_LIVE_TEST (default
build/multisig_live_test), KOGANYD and YEWD (koganyd built with --features "ycash yugen", yewd with yewd-signer beside
it; both required: scenario 7 is part of the run), OUT (default target/beta7-regtest), WALLET_SECONDS (default 30).
Exit 0 = all checks passed.
"""
import base64, json, os, re, shutil, signal, subprocess, sys, time, urllib.error, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..'))
YCASHD = os.environ.get('YCASHD', os.path.join(os.path.dirname(REPO), 'ycash6', 'src', 'ycashd'))
YECWALLET = os.environ.get('YECWALLET', REPO + '/build/bin/yecwallet')
LIVE = os.environ.get('MULTISIG_LIVE_TEST', REPO + '/build/multisig_live_test')
OUT = os.environ.get('OUT', REPO + '/target/beta7-regtest')
SECS = int(os.environ.get('WALLET_SECONDS', 30))
KOGANYD = os.environ.get('KOGANYD', '')
YEWD = os.environ.get('YEWD', '')
RPC, P2P = 31420, 31421
K_RPC, K_ZAKURA, K_INDEXER = 31422, 31423, 31424
U, P = 'yw', 'ywpass'
UPGRADES = ['-nuparams=374d694f:1', '-nuparams=8e471bd6:1', '-nuparams=66314da3:1', '-nuparams=19bd2d2f:1']
PQREADY, VAULT, YUGEN = '50515231', '6d5b7a31', '59474e30'
RPC_VERSION = 15
PROBE_SET = '11' * 32       # an attestor set id for the probe nodes: it makes yed_* registered (U-22)
fails = []
log = []
LEG = ['']       # the node line of the checks: '' ycashd, 'kogany: ' scenario 7


def rpc(m, *p):
    r = urllib.request.Request('http://127.0.0.1:%d/' % RPC, json.dumps({'id': 1, 'method': m, 'params': list(p)}).encode(),
                               {'Authorization': 'Basic ' + base64.b64encode(('%s:%s' % (U, P)).encode()).decode()})
    try:
        with urllib.request.urlopen(r, timeout=600) as a:
            status, body = a.status, a.read().decode(errors='replace')
    except urllib.error.HTTPError as e:
        status, body = e.code, e.read().decode(errors='replace')
    try:
        out = json.loads(body)
    except ValueError:
        out = None
    if not isinstance(out, dict):       # an answer that is not JSON-RPC (a proxy's page, an empty 401 body)
        log.append({'method': m, 'params': p, 'http_status': status, 'body': body})
        raise RuntimeError('%s: HTTP %d, not a JSON-RPC answer: %r' % (m, status, body.strip()[:200]))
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


def http_answer(m):
    """The HTTP status and body of one call, as a client sees them before reading the body (recorded, not checked)."""
    r = urllib.request.Request('http://127.0.0.1:%d/' % RPC, json.dumps({'id': 1, 'method': m, 'params': []}).encode(),
                               {'Authorization': 'Basic ' + base64.b64encode(('%s:%s' % (U, P)).encode()).decode()})
    try:
        with urllib.request.urlopen(r, timeout=60) as a:
            status, body = a.status, a.read().decode()
    except urllib.error.HTTPError as e:
        status, body = e.code, e.read().decode()
    print('     %s%s: HTTP %d %s' % (LEG[0], m, status, body.strip()[:160]))
    log.append({'method': m, 'http_status': status, 'body': body})
    return status


def check(cond, what):
    what = LEG[0] + what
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
        self.log = datadir + '/regtest/debug.log'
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


# koganyd's regtest activation keys (crates/zakura-chain/src/parameters/network/testnet.rs ConfiguredActivationHeights)
K_UPGRADES = [('5ba81b19', 'Overwinter'), ('76b809bb', 'Sapling'), ('374d694f', 'Ycash'), ('8e471bd6', 'Blossom'),
              ('66314da3', 'Heartwood'), ('19bd2d2f', 'Canopy'), (PQREADY, 'PQReady'), (VAULT, 'Vault'),
              (YUGEN, 'Yugen')]


class KoganyPair:
    """The kogany line's node: koganyd, and yewd in front of it on RPC (yewd serves the wallet methods and forwards the
    rest; yew/yewd/README.md "Running yewd beside koganyd"). The same arguments as Node: -nuparams and -pqfalconheight
    become koganyd's activation heights; the mined coins go to yewd's coinbase address (yewd -initwallet)."""

    def __init__(self, datadir, args):
        self.dir = datadir
        b = datadir + '/backend'
        os.makedirs(b, exist_ok=True)
        with open(datadir + '/ycash.conf', 'w') as f:
            f.write('regtest=1\nrpcuser=%s\nrpcpassword=%s\nrpcport=%d\n' % (U, P, RPC))
        yewd = [YEWD, '-datadir=' + datadir, '-conf=ycash.conf', '-regtest']
        mine = datadir + '/mineaddress'
        if not os.path.exists(mine):
            out = subprocess.run(yewd + ['-initwallet'], capture_output=True, text=True, check=True).stdout
            open(mine, 'w').write(json.loads(out)['mineaddress'])
        given = dict(a[len('-nuparams='):].split(':') for a in UPGRADES + args if a.startswith('-nuparams='))
        given.update({'5ba81b19': '1', '76b809bb': '1'})
        heights = ['%s = %s' % (key, given[branch]) for branch, key in K_UPGRADES if branch in given]
        falcon = [a.split('=', 1)[1] for a in args if a.startswith('-pqfalconheight=')]
        heights += ['pq_falcon_height = %s' % h for h in falcon]
        aset = [a.split('=', 1)[1] for a in args if a.startswith('-yellowbackattestorset=')]
        yb = ['[yellowback]', 'attestor_set = "%s"' % aset[0]] if aset else []
        toml = b + '/koganyd.toml'
        with open(toml, 'w') as f:
            f.write('\n'.join([
                '[network]', 'listen_addr = "127.0.0.1:%d"' % P2P, 'initial_testnet_peers = []', 'p2p_stack = "legacy"',
                'cache_dir = "%s/network"' % b, 'identity_dir = "%s/identity"' % b,
                '[network.network]', 'regtest = true', '[network.network.params.activation_heights]'] + heights + [
                '[network.zakura]', 'listen_addr = "127.0.0.1:%d"' % K_ZAKURA,
                '[rpc]', 'listen_addr = "127.0.0.1:%d"' % K_RPC, 'enable_cookie_auth = true', 'cookie_dir = "%s/rpc"' % b,
                'indexer_listen_addr = "127.0.0.1:%d"' % K_INDEXER,
                '[state]', 'cache_dir = "%s/state"' % b, 'ephemeral = false',
                '[mempool]', 'debug_enable_at_height = 0',
                '[mining]', 'internal_miner = false', 'miner_address = "%s"' % open(mine).read().strip()] + yb + [
                '[tracing]', 'use_color = false', 'filter = "info"']) + '\n')
        self.k = subprocess.Popen([KOGANYD, '-c', toml, 'start'], stdout=open(b + '/koganyd.out', 'a'),
                                  stderr=subprocess.STDOUT)
        self.log = datadir + '/yewd.log'
        self.p = subprocess.Popen(yewd + ['-backendrpcport=%d' % K_RPC, '-backendrpccookiefile=%s/rpc/.cookie' % b,
                                          '-backendindexer=127.0.0.1:%d' % K_INDEXER, '-stopbackend', '-debug'] +
                                  ['-pqfalconheight=%s' % h for h in falcon],
                                  stdout=open(self.log, 'a'), stderr=subprocess.STDOUT)
        for _ in range(180):
            for name, proc, out in (('koganyd', self.k, b + '/koganyd.out'), ('yewd', self.p, self.log)):
                if proc.poll() is not None:
                    raise RuntimeError('%s exited %s: %s' % (name, proc.returncode, open(out).read()[-400:]))
            try:
                rpc('getblockcount')
                return
            except Exception:
                time.sleep(1)
        raise RuntimeError('koganyd + yewd did not start')

    def stop(self):
        try:
            rpc('stop')
        except Exception:
            pass
        for proc in (self.p, self.k):
            try:
                proc.wait(120)
            except Exception:
                proc.kill()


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
    if settings:        # YECWALLET_TEST_ISOLATE keeps the settings in an INI file under $HOME (src/main.cpp)
        sdir = home + '/.yecwallet-test-settings/ycash-foundation'
        os.makedirs(sdir, exist_ok=True)
        with open(sdir + '/yecwallet.ini', 'w') as f:
            groups = {}
            for k, v in settings.items():
                g, key = k.split('/', 1)
                groups.setdefault(g, []).append('%s=%s' % (key, v))
            f.write(''.join('[%s]\n%s\n' % (g, '\n'.join(l)) for g, l in groups.items()))
    env = dict(os.environ, QT_QPA_PLATFORM='offscreen', YECWALLET_TEST_ISOLATE='1', HOME=home)
    dlog = node.log
    pos = os.path.getsize(dlog)
    out = '%s/yecwallet-%s.out' % (OUT, name)
    w = subprocess.Popen([YECWALLET, '--headless', '--no-embedded', '--conf', wconf], env=env,
                         stdout=open(out, 'w'), stderr=subprocess.STDOUT)
    try:
        time.sleep(SECS)
        check(w.poll() is None, '%s: YecWallet still running after %ds (exit %s)' % (name, SECS, w.poll()))
        # SIGINT is the signal YecWallet handles (src/main.cpp handleSignal): it closes and frees its single-instance
        # shared memory; a SIGTERM or a kill leaves the segment behind, and macOS allows 32 (kern.sysv.shmmni)
        w.send_signal(signal.SIGINT)
        try:
            w.wait(30)
        except subprocess.TimeoutExpired:
            pass
        check(w.poll() == 0, '%s: YecWallet exits 0 on SIGINT (exit %s)' % (name, w.poll()))
    finally:
        if w.poll() is None:
            w.kill()
            w.wait()
    with open(dlog, errors='replace') as f:
        f.seek(pos)
        nlog = f.read()
    check('getblockchaininfo' in nlog, '%s: YecWallet called getblockchaininfo' % name)
    text = open(out, errors='replace').read()
    bad = [l for l in text.splitlines() if 'json' in l.lower() and ('error' in l.lower() or 'exception' in l.lower())]
    check(not bad, '%s: no JSON errors in the wallet output %s' % (name, bad[:3]))


def scenario1(base, make=Node, tag=''):
    d = base + '/s1'
    n = make(d, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110'])
    try:
        mine_to(105)
        i = record(tag + 's1')
        check(status(i, PQREADY) == 'pending', 's1 at 105: PQREADY pending (%s)' % status(i, PQREADY))
        check(status(i, VAULT) is None and status(i, YUGEN) is None, 's1: no Vault or Yugen entry')
        pq = rpc('getnewaddress', '', 'pq') if not refused('getnewaddress', '', 'pq') else None
        print('     getnewaddress pq at 105: %s' % (pq or refused('getnewaddress', '', 'pq')))
        mine_to(111)
        i = record(tag + 's1')
        check(status(i, PQREADY) == 'active', 's1 at 111: PQREADY active')
        pq = pq or rpc('getnewaddress', '', 'pq')
        t = rpc('getnewaddress')
        rpc('sendtoaddress', t, 5)
        mine_to(112)
        s = wait_op(rpc('z_sendmany', t, [{'address': pq, 'amount': 1}], 1, None, 'AllowFullyTransparent'))
        check(s['status'] == 'success', 's1: post-quantum send from 110 works (%s)' % s.get('error', {}).get('message', 'ok'))
        mine_to(113)
        for m in ('getrescaninfo', 'nosuchmethod'):    # what YecWallet's startup call (connection.cpp) is answered
            http_answer(m)
        wallet_run(n, tag + 's1')
        if not tag:
            wallet_run(n, 's6', {'ui/showUpcoming': 'true'})
    finally:
        n.stop()
    return d


def scenario2(d, make=Node, tag=''):
    n = make(d, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110', '-nuparams=%s:150' % VAULT])
    try:
        mine_to(140)
        i = record(tag + 's2')
        check(status(i, VAULT) == 'pending', 's2 at 140: Vault pending (%s)' % status(i, VAULT))
        mine_to(149)
        i = record(tag + 's2')
        check(status(i, VAULT) == 'pending' and i.get('consensus', {}).get('nextblock') == VAULT,
              's2 at 149: Vault pending, nextblock %s' % i.get('consensus', {}).get('nextblock'))
        wallet_run(n, tag + 's2-149')
        mine_to(150)
        i = record(tag + 's2')
        check(status(i, VAULT) == 'active', 's2 at 150: Vault active')
        wallet_run(n, tag + 's2-150')
        h141 = rpc('getblockhash', 141)
        rpc('invalidateblock', h141)
        i = record(tag + 's2')
        check(i['blocks'] == 140 and status(i, VAULT) == 'pending', 's2 back to 140: Vault pending again')
        rpc('reconsiderblock', h141)
    finally:
        n.stop()


def scenario3(d, make=Node, tag=''):
    n = make(d, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110', '-nuparams=%s:150' % VAULT,
                 '-nuparams=%s:208' % YUGEN])
    try:
        mine_to(192)
        i = record(tag + 's3')
        check(status(i, YUGEN) == 'pending', 's3 at 192: Yugen pending (%s)' % status(i, YUGEN))
        mine_to(208)
        i = record(tag + 's3')
        check(status(i, YUGEN) == 'active', 's3 at 208: Yugen active')
        # the first two Vault blocks, for scenario 4 (submitted again to the rewound node)
        VAULT_BLOCKS[tag] = [(rpc('getblockhash', h), rpc('getblock', rpc('getblockhash', h), 0)) for h in (150, 151)]
        wallet_run(n, tag + 's3')
    finally:
        n.stop()


# Scenario 4's node answer, per line: the tip each node keeps on the copied datadir started without the Vault height,
# and the line of its own log that says why. ycashd rewinds to the last block it validated under the same branch
# (main.cpp "Last validated block at height ..."); koganyd revalidates its non-finalized backup and refuses the first
# block whose chain history root differs without Vault (151: block 150 commits to the history up to 149). Both judge
# 150 valid and 151 invalid without Vault: ycashd accepts 150 submitted again (bad-heartwood-root-in-block for 151), so
# both lines end at their own block 150.
VAULT_BLOCKS = {}       # tag: [(hash, hex) of blocks 150 and 151], recorded by scenario 3
S4_ANSWER = {'': (149, 'Last validated block at height 149, active height is 208; rewind length 59', '/regtest/debug.log'),
             'k-': (150, 'InvalidChainHistoryRoot', '/backend/koganyd.out')}


def ini_upgrades(home):
    """The [upgrades] group YecWallet saved under this home (YECWALLET_TEST_ISOLATE: an INI file)."""
    ini = home + '/.yecwallet-test-settings/ycash-foundation/yecwallet.ini'
    saved, group = {}, None
    for line in open(ini, errors='replace') if os.path.exists(ini) else []:
        line = line.strip()
        if line.startswith('['):
            group = line[1:-1]
        elif group == 'upgrades' and '=' in line:
            k, v = line.split('=', 1)
            saved[k.replace('\\', '/')] = v
    return saved


def scenario4(d, make=Node, tag=''):
    """The datadir of scenarios 2 and 3 (Vault at 150, tip 208), copied and started without the Vault height. The node
    must start, keep the tip of S4_ANSWER and log its reason, and report no Vault; YecWallet, with the home of s2-150
    (Vault 150 saved), must read that answer: it saves Vault as not set (-1)."""
    c = d + '-copy'
    shutil.copytree(d, c, symlinks=True, ignore=shutil.ignore_patterns('*.lock', 'LOCK', 'ycashd.out', '.cookie'))
    tip, reason, logname = S4_ANSWER[tag]
    pos = os.path.getsize(c + logname) if os.path.exists(c + logname) else 0
    try:
        n = make(c, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110'])
    except RuntimeError as e:
        check(False, 's4: the node starts on the copied datadir without Vault (%s)' % str(e)[-300:])
        return
    try:
        i = record(tag + 's4')
        check(i['blocks'] == tip, 's4: the node keeps tip %d (%s)' % (tip, i['blocks']))
        check(status(i, VAULT) is None, 's4: the node reports no Vault (%s)' % status(i, VAULT))
        tips = rpc('getchaintips')
        check([t['height'] for t in tips if t['status'] == 'active'] == [tip], 's4: getchaintips active tip %d (%s)' % (tip, tips))
        with open(c + logname, errors='replace') as f:
            f.seek(pos)
            said = f.read()
        check(reason in said, 's4: the node logs why: %s' % reason)
        (h150, x150), (h151, x151) = VAULT_BLOCKS[tag]
        if tip == 149:
            got150 = rpc('submitblock', x150)
            check(got150 is None and rpc('getbestblockhash') == h150 and rpc('getblockcount') == 150,
                  's4: block 150 submitted again is accepted, tip 150 %s (%s)' % (h150, got150))
            got151 = rpc('submitblock', x151)
            check(got151 == 'bad-heartwood-root-in-block' and rpc('getblockcount') == 150,
                  's4: block 151 submitted again is refused: %s' % got151)
        check(rpc('getbestblockhash') == h150, 's4: the tip is the block 150 mined in scenario 2 (%s)' % h150)
        home = '%s/home-%ss4' % (OUT, tag)
        shutil.copytree('%s/home-%ss2-150' % (OUT, tag), home, symlinks=True)
        before = ini_upgrades(home).get('regtest/Vault')
        wallet_run(n, tag + 's4')
        after = ini_upgrades(home).get('regtest/Vault')
        check(before == '150' and after == '-1', 's4: YecWallet read the answer: saved Vault %s, then %s' % (before, after))
    finally:
        n.stop()


def scenario7(base):
    """Scenarios 1, 2 and 3 with koganyd + yewd as the node: the same checkpoints and checks (gate parity)."""
    LEG[0] = 'kogany: '
    try:
        d = scenario1(base + '/k', KoganyPair, 'k-')
        scenario2(d, KoganyPair, 'k-')
        scenario3(d, KoganyPair, 'k-')
        scenario4(d, KoganyPair, 'k-')
    finally:
        LEG[0] = ''


def version_of(binary):
    """The --version text of a binary and the commit in it (None without one)."""
    try:
        r = subprocess.run([binary, '--version'], capture_output=True, text=True, timeout=60)
        text = (r.stdout + r.stderr).strip()
    except (OSError, subprocess.SubprocessError) as e:
        return 'cannot run %s: %s' % (binary, e), None
    m = re.search(r'(?<![0-9a-zA-Z])g?([0-9a-f]{9,40})(?![0-9a-zA-Z])', text)
    return text, m.group(1) if m else None


def probe(base, make, line, binaries):
    """One node line on a fresh regtest datadir with an attestor set: each binary's --version and commit (from --version,
    else from the clean git tree the binary sits in), and yed_getinfo.rpcversion (unconditional: the probe always has
    the set yed_* needs)."""
    entry = {'binaries': {}}
    for name, path in binaries:
        text, commit = version_of(path)
        source = '--version'
        if not commit:      # yewd's --version names no commit: the tree the binary was built in (clean) names it
            tree = os.path.dirname(os.path.abspath(path))
            head = subprocess.run(['git', '-C', tree, 'rev-parse', 'HEAD'], capture_output=True, text=True)
            dirty = subprocess.run(['git', '-C', tree, 'status', '--porcelain', '--untracked-files=no'],
                                   capture_output=True, text=True)
            if head.returncode == 0 and dirty.returncode == 0 and not dirty.stdout.strip():
                commit, source = head.stdout.strip(), 'build tree'
        first = text.splitlines()[0] if text else ''
        entry['binaries'][name] = {'path': path, 'version': first, 'commit': commit, 'commit_from': source}
        print('     %s: %s --version: %s (commit %s, from the %s)' % (line, name, first, commit, source))
    n = make(base + '/probe-' + line, ['-nuparams=%s:110' % PQREADY, '-pqfalconheight=110', '-nuparams=%s:150' % VAULT,
                                       '-yellowbackattestorset=' + PROBE_SET])
    try:
        entry['rpcversion'] = rpc('yed_getinfo').get('rpcversion')
        entry['subversion'] = rpc('getnetworkinfo').get('subversion')
    finally:
        n.stop()
    print('     %s: yed_getinfo.rpcversion %s, subversion %s' % (line, entry['rpcversion'], entry['subversion']))
    return entry


def node_identity(base):
    """nodes.json: the commit and rpcversion of every node binary of the run; None if one is missing."""
    lines = {'ycashd': probe(base, Node, 'ycashd', [('ycashd', YCASHD)])}
    LEG[0] = 'kogany: '
    try:
        lines['kogany'] = probe(base, KoganyPair, 'kogany', [('koganyd', KOGANYD), ('yewd', YEWD)])
    finally:
        LEG[0] = ''
    with open(OUT + '/nodes.json', 'w') as f:
        json.dump(lines, f, indent=1)
    missing = ['%s commit' % b for e in lines.values() for b, v in e['binaries'].items() if not v['commit']]
    missing += ['%s rpcversion' % l for l, e in lines.items() if not isinstance(e.get('rpcversion'), int)]
    if missing:
        print('REFUSED: no %s (nodes.json); build each binary at the branch tip' % ', '.join(missing))
        return None
    for l, e in lines.items():
        check(e['rpcversion'] == RPC_VERSION, '%s: yed_getinfo rpcversion %d (%s)' % (l, RPC_VERSION, e['rpcversion']))
    return lines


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
    missing = [n for n, b in (('YCASHD', YCASHD), ('KOGANYD', KOGANYD), ('YEWD', YEWD)) if not os.path.exists(b)]
    if missing:
        print('REFUSED: %s must name the node binaries' % ', '.join(missing))
        return 2
    try:
        ids = node_identity(base)
    except RuntimeError as e:
        print('REFUSED: a node probe failed: %s' % e)
        return 2
    if ids is None:
        return 2
    d = scenario1(base)
    scenario2(d)
    scenario3(d)
    scenario4(d)
    beta7_calls(base)
    print('     scenario 5 (fast-testnet profile): not a regtest scenario')
    scenario7(base)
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
