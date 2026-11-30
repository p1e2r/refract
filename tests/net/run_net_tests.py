#!/usr/bin/env python3
"""Two-process co-op scenarios for Refract (MIT). Original synthetic content only.

Starts a host and a client (headless, --norender, under xvfb when there is no display) on a synthetic test install built by
tools/make_test_install.py, with a network simulator on both ends (latency/jitter/loss per direction, so RTT = 2 x latency),
and asserts on the NETSTATE / NETSTAT lines the scripts print (see tests/net/*.txt).

usage: run_net_tests.py <refract binary> [--relay <refract-relay binary>] [--only name,name] [--keep]
"""
import argparse, os, re, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(REPO, "tools"))

def build_roots(work):
    import make_test_install as mti
    out = os.path.join(work, "inst")
    mti.main(out)
    root = os.path.join(out, "TestInstall", "Portal 2")
    pk = os.path.join(root, "portal2")
    dirb = open(os.path.join(pk, "pak01_dir.vpk"), "rb").read()
    arch = [open(os.path.join(pk, "pak01_000.vpk"), "rb").read()]
    bsp = bytearray(mti.read_vpk(dirb, arch)["maps/rf_test_chamber.bsp"])
    bad = os.path.join(work, "root_tampered")                      # same install, one byte of the map changed (a different build of the map)
    shutil.copytree(root, bad)
    os.makedirs(os.path.join(bad, "portal2", "maps"), exist_ok=True)
    bsp[-1] ^= 0x55
    open(os.path.join(bad, "portal2", "maps", "rf_test_chamber.bsp"), "wb").write(bytes(bsp))
    empty = os.path.join(work, "root_nomaps")                      # an install that has no such map at all
    os.makedirs(os.path.join(empty, "portal2"))
    shutil.copy(os.path.join(pk, "gameinfo.txt"), os.path.join(empty, "portal2", "gameinfo.txt"))
    return root, bad, empty

def spawn(binary, args, log):
    cmd = [binary] + args
    if not os.environ.get("DISPLAY") and shutil.which("xvfb-run"):
        cmd = ["xvfb-run", "-a", "-s", "-screen 0 800x600x24"] + cmd
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", REFRACT_NO_AUDIO="1")
    return subprocess.Popen(cmd, stdout=open(log, "w"), stderr=subprocess.STDOUT, env=env)

def lines(path, prefix):
    return [l.strip() for l in open(path, errors="replace") if l.startswith(prefix)]

def kv(line):
    t = line.split()
    if t and t[0] in ("NETSTATE", "NETSTAT"): t = t[1:]
    d, i = {}, 0
    while i < len(t):
        if t[i] in ("local", "remote", "cube"):
            d[t[i]] = tuple(float(x) for x in t[i + 1:i + 4]); i += 4
        elif t[i] in ("p2", "p3"):
            d[t[i]] = tuple(float(x) for x in t[i + 1:i + 4]); i += 4
        elif t[i] == "n": i += 4
        elif i + 1 < len(t): d[t[i]] = t[i + 1]; i += 2
        else: i += 1
    return d

def close(a, b, tol): return all(abs(x - y) <= tol for x, y in zip(a, b))

class Run:
    def __init__(self, name, host, client, sim="", hroot=None, croot=None, relay=None):
        self.name, self.host, self.client, self.sim, self.hroot, self.croot, self.relay = name, host, client, sim, hroot, croot, relay

def run_pair(binary, work, r, root, port, relay_addr=None):
    h, c = os.path.join(work, r.name + ".host.log"), os.path.join(work, r.name + ".client.log")
    simargs = ["--netsim", r.sim] if r.sim else []
    base = ["--size", "640", "360", "--norender"]
    if relay_addr:
        hp = spawn(binary, ["--host", "--relay", relay_addr, "--code", "TEST" + str(port), "--script", os.path.join(HERE, r.host), "--root", r.hroot or root] + base + simargs, h)
        time.sleep(2)
        cp = spawn(binary, ["--relay", relay_addr, "--code", "TEST" + str(port), "--script", os.path.join(HERE, r.client), "--root", r.croot or root] + base + simargs, c)
    else:
        hp = spawn(binary, ["--host", str(port), "--script", os.path.join(HERE, r.host), "--root", r.hroot or root] + base + simargs, h)
        time.sleep(2)
        cp = spawn(binary, ["--connect", "127.0.0.1:%d" % port, "--script", os.path.join(HERE, r.client), "--root", r.croot or root] + base + simargs, c)
    for p in (hp, cp):
        try: p.wait(timeout=120)
        except subprocess.TimeoutExpired: p.kill()
    return h, c

fails = []
def check(cond, msg):
    print(("  ok    " if cond else "  FAIL  ") + msg)
    if not cond: fails.append(msg)

def last_state(path, role): 
    s = [kv(l) for l in lines(path, "NETSTATE")]
    return s[-1] if s else None

def stat(path, prefix):
    s = lines(path, "NETSTAT " + prefix)
    return kv(s[-1]) if s else {}

def stat_nums(path, prefix):
    s = lines(path, "NETSTAT " + prefix)
    d = {}
    if s:
        t = s[-1].split()
        for i in range(len(t) - 1):
            try: d[t[i]] = float(t[i + 1])
            except ValueError: pass
    return d

def scenario(binary, work, root, bad, empty, name, port, relay_addr=None):
    SIM = "75,10,5"
    runs = {
        "basic":      Run("basic", "host_basic.txt", "client_basic.txt"),
        "basic_sim":  Run("basic_sim", "host_basic.txt", "client_basic.txt", SIM),
        "move_sim":   Run("move_sim", "host_move.txt", "client_move.txt", SIM),
        "portal":     Run("portal", "host_portal.txt", "client_portal.txt"),
        "portal_sim": Run("portal_sim", "host_portal.txt", "client_portal.txt", SIM),
        "rollback":   Run("rollback", "host_rollback.txt", "client_rollback.txt", "100,0,0"),
        "carry":      Run("carry", "host_carry.txt", "client_carry.txt"),
        "carry_sim":  Run("carry_sim", "host_carry.txt", "client_carry.txt", SIM),
        "mismatch":   Run("mismatch", "host_mismatch.txt", "client_mismatch.txt", croot=bad),
        "nomap":      Run("nomap", "host_mismatch.txt", "client_mismatch.txt", croot=empty),
        "relay":      Run("relay", "host_basic.txt", "client_basic.txt"),
    }
    r = runs[name]
    h, c = run_pair(binary, work, r, root, port, relay_addr if name == "relay" else None)
    print("== %s%s" % (name, "  (netsim latency/jitter/loss = %s ms/ms/%% each way)" % r.sim if r.sim else ""))
    hs, cs = last_state(h, "host"), last_state(c, "client")
    hn, cn = stat_nums(h, "host"), stat_nums(c, "client")
    if name in ("mismatch", "nomap"):
        want = "Map mismatch" if name == "mismatch" else "not in your game files"
        check(any(want in l for l in lines(c, "NETFAIL")), "client refuses with a clear message (%s)" % want)
        check(any("Partner could not join" in l and want in l for l in open(h, errors="replace")), "host is told why the partner could not join")
        check(any("still hosting" in l for l in lines(h, "NETSTATUS")), "host keeps hosting")
        return
    check(hs is not None and cs is not None, "both sides printed their state")
    if not (hs and cs): return
    check(close(hs["remote"], cs["local"], 0.5), "host's remote player == client's local player  %s vs %s" % (hs["remote"], cs["local"]))
    check(close(hs["local"], cs["remote"], 0.5), "client's remote player == host's local player  %s vs %s" % (hs["local"], cs["remote"]))
    check(hs["cube"] and close(hs["cube"], cs["cube"], 5.0 if "sim" in name or name == "carry" else 0.5), "cube agrees %s vs %s" % (hs["cube"], cs["cube"]))
    if name in ("basic", "basic_sim", "move_sim", "relay"):   # (portal/carry scripts teleport the client on purpose: rpos / portal traversal)
        check(cn.get("avg_corr", 99) < 0.5, "prediction error small: avg_corr %.3f" % cn.get("avg_corr", -1))
        check(cn.get("max_corr", 99) < 1.0, "prediction error small: max_corr %.2f" % cn.get("max_corr", -1))
        check(cn.get("hard_snaps", 99) == 0, "no hard snaps")
        jt = re.search(r"jerk_ticks (\d+)/", open(c, errors="replace").read())
        check(jt is not None and int(jt.group(1)) == 0, "no camera jerks (steps over 6 units)")
        check(cn.get("avg_snap_bytes", 999) < 80, "delta snapshots are small: %.0f bytes" % cn.get("avg_snap_bytes", -1))
    if name.startswith("portal"):
        check(hs.get("portals") == "0011" and cs.get("portals") == "0011", "client's two portals exist on both sides (portals %s / %s)" % (hs.get("portals"), cs.get("portals")))
        check("p2" in hs and "p2" in cs and close(hs["p2"], cs["p2"], 0.5) and close(hs["p3"], cs["p3"], 0.5), "partner portal positions agree")
        check(hn.get("shots_ok", 0) >= 2, "host accepted both shots")
        cstates = [kv(l) for l in lines(c, "NETSTATE")]
        check(any(abs(s["local"][0] - 456.0) > 100 for s in cstates), "client walked through its own portal pair (teleported)")
    if name == "rollback":
        seq = [kv(l).get("portals") for l in lines(c, "NETSTATE")]
        check(seq[:3] == ["0010", "0000", "0010"], "provisional portal shown, rolled back on refusal, then placed (client portals %s)" % seq)
        check(hn.get("shots_rejected", 0) == 1 and hn.get("shots_ok", 0) == 1, "host rejected one shot and accepted one")
    if name.startswith("carry"):
        check(hs.get("door") == "1.00" and cs.get("door") == "1.00", "door open on both sides (%s / %s)" % (hs.get("door"), cs.get("door")))
        check(hs.get("button") == "1" and cs.get("button") == "1", "button pressed on both sides")

ALL = ["basic", "basic_sim", "move_sim", "portal", "portal_sim", "rollback", "carry", "carry_sim", "mismatch", "nomap"]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary"); ap.add_argument("--relay"); ap.add_argument("--only"); ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    work = tempfile.mkdtemp(prefix="rfnet_")
    try:
        root, bad, empty = build_roots(work)
        names = a.only.split(",") if a.only else list(ALL)
        relay_proc = None
        if a.relay and not a.only:
            names.append("relay")
        if "relay" in names:
            if not a.relay: sys.exit("--relay <refract-relay binary> is needed for the relay scenario")
            relay_proc = subprocess.Popen([a.relay, "--port", "27391", "--quiet"]); time.sleep(0.5)
        port = 27300
        for n in names:
            port += 1
            scenario(os.path.abspath(a.binary), work, root, bad, empty, n, port, "127.0.0.1:27391")
    finally:
        if relay_proc: relay_proc.terminate()
        if a.keep: print("logs in", work)
        else: shutil.rmtree(work, ignore_errors=True)
    print("\n%d check(s) failed" % len(fails) if fails else "\nall net scenarios passed")
    for f in fails: print(" -", f)
    sys.exit(1 if fails else 0)

if __name__ == "__main__":
    main()
