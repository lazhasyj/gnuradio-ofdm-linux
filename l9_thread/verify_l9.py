#!/usr/bin/env python3
"""Level 9 最终正确性复核: select/poll × workers 1/4/8, STATUS 必须返回 ber=6.164e-05."""
import subprocess, time, socket, os, signal, re

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.join(HERE, "ctrl_server")
DATA, TX = "../data/ber_rx_l8.dat", "../data/ber_tx_l8.dat"
BASE = 6.164e-05

def start(io, w, port, log):
    subprocess.run(["pkill","-f","ctrl_server --io"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.3)
    lf = open(log, "w")
    p = subprocess.Popen([SERVER,"--io",io,"--workers",str(w),"--port",str(port),
                          "--data",DATA,"--tx",TX], stdout=lf, stderr=lf,
                         start_new_session=True, cwd=HERE)
    for _ in range(50):
        try:
            s = socket.create_connection(("127.0.0.1",port),timeout=0.5)
            s.sendall(b"STATUS\n"); s.settimeout(0.5); d=b""
            while b"\n" not in d:
                c=s.recv(4096)
                if not c: break
                d+=c
            s.close()
            if b"ber=" in d: return p
        except OSError:
            time.sleep(0.1)
    raise RuntimeError("not up io=%s w=%d"%(io,w))

def cmd(port, c, timeout=2.0):
    s=socket.create_connection(("127.0.0.1",port),timeout=timeout)
    s.sendall((c+"\n").encode()); s.settimeout(timeout); d=b""
    while b"\n" not in d:
        ch=s.recv(4096)
        if not ch: break
        d+=ch
    s.close(); return d.decode(errors="replace")

def parse(st, key):
    m = re.search(r"%s=(\S+)"%key, st)
    return m.group(1) if m else None

ok_all = True
port = 15200
for io in ["select","poll"]:
    for w in [1,4,8]:
        port += 1
        p = start(io, w, port, "/tmp/v_%s_%d.log"%(io,w))
        try:
            cmd(port,"START"); time.sleep(1.5)
            st = cmd(port,"STATUS")
            ber = float(parse(st,"ber")); err = int(parse(st,"err"))
            tput = parse(st,"tput"); iom = parse(st,"io"); wk = parse(st,"workers")
            # 允许浮点微小误差: ber 应等于基线 (误差 < 1e-9)
            passed = abs(ber - BASE) < 1e-9
            tag = "PASS" if passed else "FAIL"
            if not passed: ok_all = False
            print("[%s] io=%-6s workers=%s -> ber=%.3e err=%d tput=%s io_field=%s workers_field=%s"
                  % (tag, io, w, ber, err, tput, iom, wk))
        finally:
            try: cmd(port,"SHUTDOWN",timeout=2.0)
            except: pass
            try: os.killpg(os.getpgid(p.pid), signal.SIGTERM)
            except: pass
            try: p.wait(timeout=3)
            except:
                try: p.kill()
                except: pass
        time.sleep(0.5)

print("==== ALL PASS ====" if ok_all else "==== SOME FAILED ====")
