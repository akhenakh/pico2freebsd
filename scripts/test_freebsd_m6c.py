#!/usr/bin/env python3
"""Boot the M6c combined image on rp2350sim and verify SSH runs in the FreeBSD kernel
on core 0 over the real FreeBSD TCP stack and the raw CYW43439 Ethernet
bridge on core 1."""
import argparse
import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
DEFAULT_SIM = HERE.parent / "rp2350sim" / "rp2350sim"
DEFAULT_FW = HERE / "build" / "freebsd-m6c.elf"
BOARDS = HERE / "boards" / "pico2bsd.yaml"
LOG = HERE / "build" / "test_freebsd_m6c.log"
ERRLOG = HERE / "build" / "test_freebsd_m6c.stderr.log"


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def run_ssh(port, command, askpass, timeout=45):
    env = os.environ.copy()
    env["SSH_ASKPASS"] = str(askpass)
    env["SSH_ASKPASS_REQUIRE"] = "force"
    env["DISPLAY"] = ":0"
    argv = [
        "setsid", "-w", "ssh",
        "-o", "ConnectTimeout=10",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "PreferredAuthentications=password",
        "-o", "PubkeyAuthentication=no",
        "-o", "KexAlgorithms=curve25519-sha256",
        "-o", "Ciphers=aes128-ctr",
        "-o", "MACs=hmac-sha2-256",
        "-p", str(port), "root@127.0.0.1", command,
    ]
    r = subprocess.run(argv, env=env, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=timeout)
    return r.returncode, r.stdout.decode("utf-8", "replace"), \
        r.stderr.decode("utf-8", "replace")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sim", type=Path, default=DEFAULT_SIM)
    ap.add_argument("--fw", type=Path, default=DEFAULT_FW)
    args = ap.parse_args()
    if not args.fw.exists():
        raise SystemExit(f"missing firmware {args.fw} (run ./freebsd/build_m6c.sh)")
    if shutil.which("ssh") is None or shutil.which("setsid") is None:
        raise SystemExit("OpenSSH client and setsid are required")

    LOG.parent.mkdir(parents=True, exist_ok=True)
    port = free_port()
    board_tmp = Path("/tmp/opencode/pico2bsd-m6c-board.yaml")
    board_tmp.parent.mkdir(parents=True, exist_ok=True)
    board_tmp.write_text(BOARDS.read_text().replace(
        "127.0.0.1:2222=10.0.2.15:22",
        f"127.0.0.1:{port}=10.0.2.15:22"))
    askpass = Path("/tmp/opencode/pico2bsd-m6c-askpass.sh")
    askpass.write_text("#!/bin/sh\necho freebsd\n")
    askpass.chmod(0o755)

    logf = open(LOG, "wb")
    errf = open(ERRLOG, "wb")
    proc = subprocess.Popen([
        str(args.sim), "-boards", str(board_tmp), "-board", "pico2bsd",
        "-fw", str(args.fw), "-seconds", "120", "-wall-timeout", "120s",
        "-log-format", "text",
    ], stdout=logf, stderr=errf)
    ok = True
    try:
        deadline = time.monotonic() + 45
        booted = False
        while time.monotonic() < deadline:
            data = LOG.read_bytes()
            if b"rp2350: M6c sshd listening on 10.0.2.15:22" in data:
                booted = True
                break
            if proc.poll() is not None:
                break
            time.sleep(0.05)
        if not booted:
            print("FAIL: M6c sshd did not start listening", file=sys.stderr)
            ok = False
        else:
            time.sleep(0.2)
            rc, out, err = run_ssh(port, "uname -a; cat /hello.txt; ls; ifconfig", askpass)
            checks = [
                ("ssh exec exit status", rc == 0, f"rc={rc} err={err[-300:]!r}"),
                ("core0 FreeBSD uname", "FreeBSD 15.2-RELEASE-p0 RP2350" in out, out),
                ("core0/core1 split line", "core0=FreeBSD kernel+SSH core1=CYW43439 raw bridge (M6c)" in out, out),
                ("cat /hello.txt via FreeBSD VFS", "hello from FreeBSD ramfs" in out, out),
                ("ls ramfs", "hello.txt" in out and "created.txt" in out, out),
                ("ifconfig et0", "et0:" in out and "10.0.2.15" in out, out),
                ("core1 Wi-Fi SSID", "Test Network" in out, out),
            ]
            for name, good, detail in checks:
                print(f"{'ok' if good else 'FAIL'}: {name}")
                if not good:
                    ok = False
                    print(f"  detail: {detail}")
        console = LOG.read_text(errors="replace")
        for needle in [
            "rp2350: M4 VFS/ramfs/syscall/userland selftest OK",
            "rp2350: M6 FreeBSD mbuf/socket/netinet loopback selftest OK",
            "rp2350: M6b raw Ethernet UDP/NTP selftest OK",
            "rp2350: M3 kthread/mutex/sx/sleepq/callout selftest OK",
            "rp2350: M6c sshd listening on 10.0.2.15:22",
        ]:
            good = needle in console
            print(f"{'ok' if good else 'FAIL'}: console contains {needle!r}")
            if not good:
                ok = False
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        logf.close()
        errf.close()
    if not ok:
        print(f"logs: {LOG} {ERRLOG}", file=sys.stderr)
        sys.exit(1)
    print("M6c OK")


if __name__ == "__main__":
    main()
