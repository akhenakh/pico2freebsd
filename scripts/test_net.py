#!/usr/bin/env python3
"""Boot FreeBSD/RP2350 on rp2350sim and verify console, Wi-Fi and networking.

Checks:
  - kernel boot banner and shell prompt on USB CDC
  - uname/sysctl/ifconfig and FreeBSD libkern-backed shell parsing
  - Wi-Fi scan lists the virtual AP
  - Wi-Fi join + DHCP lease (10.0.2.15)
  - DNS resolution of app.lan (10.0.2.2)
  - ICMP echo to the gateway
  - HTTP/1.0 GET with fetch through the CYW43439 NAT to a host server

Writes build/test_net.log and build/test_net.stderr.log.
"""
import argparse
import functools
import hashlib
import http.server
import os
import re
import socketserver
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
DEFAULT_SIM = HERE.parent / "rp2350sim" / "rp2350sim"
BOARDS = HERE / "boards" / "pico2bsd.yaml"
BOARD = "pico2bsd"
FW = HERE / "build" / "pico2bsd.elf"
LOG = HERE / "build" / "test_net.log"
ERRLOG = HERE / "build" / "test_net.stderr.log"
PAYLOAD = b"hello-from-pico2bsd-0123456789\n" * 40
PAYLOAD_MD5 = hashlib.md5(PAYLOAD).hexdigest()

PROMPT = b"pico2bsd# "


class Console:
    def __init__(self, argv, err_path):
        self.buf = bytearray()
        self.lock = threading.Lock()
        self.cond = threading.Condition(self.lock)
        self.pos = 0
        self.done = False
        self.err_file = open(err_path, "wb")
        self.proc = subprocess.Popen(
            argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=self.err_file, bufsize=0)
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        fd = self.proc.stdout.fileno()
        while True:
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                chunk = b""
            if not chunk:
                with self.cond:
                    self.done = True
                    self.cond.notify_all()
                return
            with self.cond:
                self.buf.extend(chunk)
                self.cond.notify_all()

    def wait_prompt(self, timeout=30):
        deadline = time.monotonic() + timeout
        with self.cond:
            while True:
                idx = bytes(self.buf).find(PROMPT, self.pos)
                if idx >= 0:
                    data = bytes(self.buf[self.pos:idx + len(PROMPT)])
                    self.pos = idx + len(PROMPT)
                    return data.decode("utf-8", "replace")
                if self.done:
                    raise RuntimeError("simulator exited:\n" + bytes(self.buf[-1500:]).decode("utf-8", "replace"))
                left = deadline - time.monotonic()
                if left <= 0:
                    raise RuntimeError("timeout waiting for prompt:\n" + bytes(self.buf[self.pos:]).decode("utf-8", "replace"))
                self.cond.wait(left)

    def run(self, cmd, timeout=30):
        self.proc.stdin.write((cmd + "\n").encode())
        self.proc.stdin.flush()
        out = self.wait_prompt(timeout)
        return re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", out)

    def close(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        self.err_file.close()


class ReuseServer(socketserver.TCPServer):
    allow_reuse_address = True


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sim", type=Path, default=DEFAULT_SIM)
    ap.add_argument("--fw", type=Path, default=FW)
    ap.add_argument("--virtual-seconds", default="120")
    ap.add_argument("--wall-timeout", default="60s")
    args = ap.parse_args()

    if not args.fw.exists():
        raise SystemExit(f"missing firmware: {args.fw} (run ./build.sh)")

    srvdir = Path("/tmp/opencode/pico2bsd-srv")
    srvdir.mkdir(parents=True, exist_ok=True)
    (srvdir / "hello.txt").write_bytes(PAYLOAD)

    class Handler(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *a):
            pass

    httpd = ReuseServer(("127.0.0.1", 0),
                        functools.partial(Handler, directory=str(srvdir)))
    port = httpd.server_address[1]
    threading.Thread(target=httpd.serve_forever, daemon=True).start()

    argv = [
        str(args.sim), "-boards", str(BOARDS), "-board", BOARD,
        "-fw", str(args.fw), "-seconds", args.virtual_seconds,
        "-wall-timeout", args.wall_timeout, "-stdin", "-log-format", "text",
    ]
    console = Console(argv, ERRLOG)
    transcript = []
    failures = []

    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (f": {detail}" if detail and not ok else ""))
        if not ok:
            failures.append(name)

    try:
        boot = console.wait_prompt(30)
        transcript.append(boot)
        check("boot banner", "FreeBSD/RP2350" in boot and "kernel: boot complete" in boot)
        check("boot auto-join", "wlan0: link up" in boot, boot[-300:])

        cases = [
            ("uname -a", ["FreeBSD pico2 15.2-RP2350", "arm"]),
            ("sysctl kern.ostype", ["FreeBSD"]),
            ("ifconfig", ["inet 10.0.2.15", "dhcp bound", "ssid \"Test Network\"", "status: up"]),
            ("wifi scan", ["Test Network", "1 network found"]),
            ("wifi join \"Test Network\" secret123", ["connected to \"Test Network\"", "10.0.2.15"]),
            ("dhcp", ["dhcp: bound ip=10.0.2.15", "gw=10.0.2.2"]),
            ("ping 10.0.2.2 2", ["2 packets transmitted, 2 received", "0% packet loss"]),
            (f"fetch http://app.lan:{port}/hello.txt", ["fetch: received", "hello-from-pico2bsd"]),
            (f"fetch http://10.0.2.2:{port}/hello.txt", ["fetch: received", "hello-from-pico2bsd"]),
            ("dmesg", ["FreeBSD libkern (15.2)", "CYW43439 gSPI"]),
        ]
        for cmd, needles in cases:
            out = console.run(cmd, timeout=45)
            transcript.append(out)
            missing = [n for n in needles if n not in out]
            check(cmd, not missing, f"missing {missing} in: {out[-300:]!r}")

        # Verify the full HTTP body arrived through the NAT.
        fetch_out = transcript[-3]
        check("fetch payload complete", str(len(PAYLOAD)) in fetch_out)

        # hostname mutation and uname reflects it
        out = console.run("hostname rp2350", 15)
        transcript.append(out)
        out = console.run("uname -n", 15)
        transcript.append(out)
        check("hostname", "rp2350" in out, out)
        out = console.run("hostname pico2", 15)
        transcript.append(out)
    except Exception as exc:
        print(f"ERROR: {exc}")
        failures.append("console")
    finally:
        console.close()
        httpd.shutdown()
        LOG.write_text("".join(transcript))

    print(f"transcript: {LOG}")
    print(f"sim log:    {ERRLOG}")
    if failures:
        print("FAILED: " + ", ".join(failures))
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
