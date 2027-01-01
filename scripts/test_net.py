#!/usr/bin/env python3
"""Boot FreeBSD/RP2350 on rp2350sim and verify console, filesystem, SSH, Wi-Fi and network.

Checks:
  - kernel boot banner and shell prompt on USB CDC (OS core, core 0)
  - filesystem commands (ls, cat, redirection, mkdir, cd, rm)
  - Wi-Fi scan/join + DHCP on the network core (core 1)
  - DNS, ICMP ping and HTTP/1.0 fetch
  - SSH exec channels, nested network commands, exit status and interactive shell
    (root password "freebsd") through a host port forward to guest :22

Writes build/test_net.log and build/test_net.stderr.log.
"""
import argparse
import functools
import hashlib
import http.server
import os
import re
import shutil
import socket
import socketserver
import subprocess
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
DEFAULT_SIM = HERE.parent / "rp2350sim" / "rp2350sim"
BOARDS = HERE / "boards" / "pico2bsd.yaml"
BOARD = "pico2bsd"
FW = HERE / "build" / "legacy" / "pico2bsd.elf"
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


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def make_board_yaml(port, out_path):
    text = BOARDS.read_text()
    text = text.replace("127.0.0.1:2222=10.0.2.15:22",
                        f"127.0.0.1:{port}=10.0.2.15:22")
    out_path.write_text(text)


def run_ssh(port, args, askpass, timeout=45, extra=None, input_data=None):
    if shutil.which("setsid") is None or shutil.which("ssh") is None:
        raise RuntimeError("OpenSSH client or setsid not found")
    env = os.environ.copy()
    env["SSH_ASKPASS"] = str(askpass)
    env["SSH_ASKPASS_REQUIRE"] = "force"
    env["DISPLAY"] = ":0"
    cmd = [
        "setsid", "-w", "ssh",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "PreferredAuthentications=password",
        "-o", "PubkeyAuthentication=no",
        "-o", "KexAlgorithms=curve25519-sha256",
        "-o", "Ciphers=aes128-ctr",
        "-o", "MACs=hmac-sha2-256",
        "-p", str(port), "root@127.0.0.1",
    ]
    if extra:
        cmd += extra
    cmd += args
    r = subprocess.run(cmd, env=env, input=input_data,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       timeout=timeout)
    return r.returncode, r.stdout.decode("utf-8", "replace"), r.stderr.decode("utf-8", "replace")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sim", type=Path, default=DEFAULT_SIM)
    ap.add_argument("--fw", type=Path, default=FW)
    ap.add_argument("--virtual-seconds", default="600")
    ap.add_argument("--wall-timeout", default="180s")
    args = ap.parse_args()

    if not args.fw.exists():
        raise SystemExit(f"missing firmware: {args.fw} (run ./build_legacy.sh)")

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

    ssh_port = free_port()
    board_tmp = Path("/tmp/opencode/pico2bsd-test-board.yaml")
    make_board_yaml(ssh_port, board_tmp)
    askpass = Path("/tmp/opencode/pico2bsd-askpass.sh")
    askpass.write_text("#!/bin/sh\necho freebsd\n")
    askpass.chmod(0o755)

    argv = [
        str(args.sim), "-boards", str(board_tmp), "-board", BOARD,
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
        boot = console.wait_prompt(45)
        transcript.append(boot)
        check("boot banner", "FreeBSD/RP2350" in boot and "kernel: boot complete" in boot)
        check("network core boot", "CYW43439 gSPI" in boot and "sshd: listening on port 22" in boot, boot[-400:])

        cases = [
            ("uname -a", ["FreeBSD pico2 15.2-RP2350", "arm"]),
            ("sysctl kern.ostype", ["FreeBSD"]),
            ("ifconfig", ["inet 10.0.2.15", "dhcp bound", "ssid \"Test Network\"", "status: up"]),
            ("wifi scan", ["Test Network", "1 network found"]),
            ("wifi join \"Test Network\" secret123", ["connected to \"Test Network\"", "10.0.2.15"]),
            ("dhcp", ["dhcp: bound ip=10.0.2.15", "gw=10.0.2.2"]),
            ("ls /", ["etc", "tmp", "root"]),
            ("cat /etc/motd", ["Welcome to the FreeBSD-derived RP2350 port"]),
            ("echo storage-test > /tmp/note", []),
            ("cat /tmp/note", ["storage-test"]),
            ("mkdir /tmp/dir", []),
            ("cd /tmp/dir", []),
            ("pwd", ["/tmp/dir"]),
            ("cd /tmp", []),
            ("ls /tmp", ["dir", "note"]),
            ("rm /tmp/note", []),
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

        fetch_out = next((t for t in transcript if "hello-from-pico2bsd" in t and "fetch: received" in t), "")
        check("fetch payload complete", str(len(PAYLOAD)) in fetch_out)

        # SSH exec channels, filesystem sharing, nested network RPC and exit codes.
        rc, out, err = run_ssh(ssh_port, ["uname -a"], askpass)
        check("ssh exec uname", rc == 0 and "FreeBSD pico2 15.2-RP2350" in out,
              f"rc={rc} out={out!r} err={err[-300:]!r}")
        rc, out, err = run_ssh(ssh_port, ["cat /etc/motd"], askpass)
        check("ssh exec cat", rc == 0 and "Welcome to the FreeBSD-derived RP2350 port" in out,
              f"rc={rc} out={out!r} err={err[-300:]!r}")
        rc, out, err = run_ssh(ssh_port, ["echo remote-file > /tmp/ssh.txt"], askpass)
        check("ssh exec write", rc == 0, f"rc={rc} err={err[-300:]!r}")
        out = console.run("cat /tmp/ssh.txt", timeout=20)
        transcript.append(out)
        check("ssh file visible to console", "remote-file" in out, out)
        rc, out, err = run_ssh(ssh_port, ["ping 10.0.2.2 1"], askpass)
        check("ssh exec nested ping", rc == 0 and "1 received" in out,
              f"rc={rc} out={out!r} err={err[-300:]!r}")
        rc, out, err = run_ssh(ssh_port, [f"fetch http://app.lan:{port}/hello.txt"], askpass)
        check("ssh exec nested fetch", rc == 0 and "hello-from-pico2bsd" in out,
              f"rc={rc} out={out!r} err={err[-300:]!r}")
        rc, out, err = run_ssh(ssh_port, ["nosuchcmd"], askpass)
        check("ssh exec exit status", rc != 0 and "command not found" in out,
              f"rc={rc} out={out!r} err={err[-300:]!r}")
        rc, out, err = run_ssh(
            ssh_port, ["-tt"], askpass, extra=None,
            input_data=b"pwd\rls /etc\rexit\r")
        check("ssh interactive shell", rc == 0 and "pico2bsd#" in out and "passwd" in out,
              f"rc={rc} out={out!r} err={err[-300:]!r}")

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
