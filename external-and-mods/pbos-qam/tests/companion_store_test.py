#!/usr/bin/env python3
"""JiNX's companion store helper (steamos-overlay/usr/share/JiNX/companion-store) against a fake
pbos-qamd link socket: status (also with no daemon) and install (progress, done, consent, refused).
  python3 -I companion_store_test.py <repo root>"""
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading

ROOT = sys.argv[1]
HELPER = os.path.join(ROOT, "steamos-overlay/usr/share/JiNX/companion-store")
failures = 0


def check(cond, what):
    global failures
    if not cond:
        failures += 1
        print("FAILED:", what)


SEEN = []  # every call the fake daemon got: (method, args)


def serve(path, script):
    """Answers store calls in order: script = [(method, ok, value)]."""
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(path)
    srv.listen(1)

    def run():
        conn, _ = srv.accept()
        buf = b""
        steps = list(script)
        while steps:
            while b"\n" not in buf:
                chunk = conn.recv(65536)
                if not chunk:
                    return
                buf += chunk
            line, buf = buf.split(b"\n", 1)
            msg = json.loads(line)
            SEEN.append((msg["m"], msg.get("a")))
            method, ok, value = steps.pop(0)
            if msg["s"] != "store" or msg["m"] != method:
                conn.sendall((json.dumps({"id": msg["id"], "ok": False, "error": "unexpected " + msg["m"]}) + "\n").encode())
                continue
            conn.sendall((json.dumps({"id": msg["id"], "ok": ok, ("v" if ok else "error"): value}) + "\n").encode())
        conn.close()
    t = threading.Thread(target=run, daemon=True)
    t.start()
    return srv, t


def helper(path, *args):
    env = dict(os.environ, PBOS_QAM_LINK_SOCKET=path)
    r = subprocess.run([sys.executable, "-I", HELPER, *args], capture_output=True, text=True, env=env, timeout=60)
    return r.returncode, [json.loads(l) for l in r.stdout.splitlines() if l.strip()]


with tempfile.TemporaryDirectory() as d:
    def run(name, script, *args):
        path = os.path.join(d, name + ".sock")
        SEEN.clear()
        srv, t = serve(path, script)
        out = helper(path, *args)
        srv.close()
        return out

    code, out = run("status", [("companion_status", True, {"installed": False, "available": True, "job": None})], "status")
    check(code == 0 and len(out) == 1 and out[0]["available"] and not out[0]["installed"]
          and "program" in out[0].get("consent", ""), "status available, with the consent sentence: %r" % out)

    code, out = run("installed", [("companion_status", True, {"installed": True, "available": True, "job": None})], "status")
    check(code == 0 and out == [{"installed": True, "available": True}], "status installed, no sentence: %r" % out)

    code, out = helper(os.path.join(d, "none.sock"), "status")
    check(code == 0 and out == [{"installed": False, "available": False}], "status without daemon: %r" % out)

    code, out = run("ok", [("install_companion", True, True),
                           ("companion_status", True, {"job": {"phase": "queued"}}),
                           ("companion_status", True, {"job": {"phase": "downloading", "percent": 50}}),
                           ("companion_status", True, {"installed": True, "job": {"phase": "done"}})], "install")
    check(code == 0 and out[-1]["done"] and out[-1]["ok"], "install done: %r" % out)
    check({"progress": 0.5, "text": "Downloading"} in out, "install progress: %r" % out)
    check(SEEN[0] == ("install_companion", [False]), "install without --consent asks without the OK: %r" % SEEN)

    code, out = run("ok2", [("install_companion", True, True),
                            ("companion_status", True, {"installed": True, "job": {"phase": "done"}})],
                    "install", "--consent")
    check(code == 0 and out[-1]["ok"], "install --consent done: %r" % out)
    check(SEEN[0] == ("install_companion", [True]), "install --consent passes the OK: %r" % SEEN)

    code, out = helper(os.path.join(d, "none.sock"), "install", "--yes")
    check(code == 2 and out == [], "unknown install option refused: %r" % out)

    code, out = run("consent", [("install_companion", True, True),
                                ("companion_status", True, {"job": {"phase": "error", "error": "x", "needsConsent": True}})],
                    "install")
    check(out[-1]["done"] and not out[-1]["ok"] and "OK" in out[-1]["message"], "install needs consent: %r" % out)

    code, out = run("refused", [("install_companion", False, "JiNX Companion has no release yet")], "install")
    check(len(out) == 1 and out[0]["done"] and not out[0]["ok"] and "no release" in out[0]["message"],
          "install refused: %r" % out)

    code, out = helper(os.path.join(d, "none.sock"), "install")
    check(out and out[-1]["done"] and not out[-1]["ok"], "install without daemon: %r" % out)

print("companion store: %d failed" % failures)
sys.exit(1 if failures else 0)
