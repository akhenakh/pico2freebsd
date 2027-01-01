#!/usr/bin/env python3
"""Boot a kernel SSH image on rp2350sim and verify SSH runs in the FreeBSD
kernel on core 0 over the real FreeBSD TCP stack and the raw CYW43439 Ethernet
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
DEFAULT_FW = HERE / "build" / "freebsd-ssh.elf"
BOARDS = HERE / "boards" / "pico2bsd.yaml"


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
        "-p", str(port), "root@127.0.0.1", command,
    ]
    r = subprocess.run(argv, env=env, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=timeout)
    return r.returncode, r.stdout.decode("utf-8", "replace"), \
        r.stderr.decode("utf-8", "replace")


def run_ssh_interactive(port, data, askpass, timeout=45):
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
        "-tt", "-p", str(port), "root@127.0.0.1",
    ]
    r = subprocess.run(argv, env=env, input=data.encode(),
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       timeout=timeout)
    return r.returncode, r.stdout.decode("utf-8", "replace"), \
        r.stderr.decode("utf-8", "replace")


def run_ssh_key(port, command, identity, timeout=45):
    env = os.environ.copy()
    argv = [
        "setsid", "-w", "ssh",
        "-o", "ConnectTimeout=10",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "PreferredAuthentications=publickey",
        "-o", "PubkeyAuthentication=yes",
        "-o", "PasswordAuthentication=no",
        "-o", "IdentitiesOnly=yes",
        "-o", "BatchMode=yes",
        "-i", str(identity),
        "-p", str(port), "root@127.0.0.1", command,
    ]
    r = subprocess.run(argv, env=env, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=timeout)
    return r.returncode, r.stdout.decode("utf-8", "replace"), \
        r.stderr.decode("utf-8", "replace")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sim", type=Path, default=DEFAULT_SIM)
    ap.add_argument("--fw", type=Path, default=None)
    ap.add_argument("--boards", type=Path, default=BOARDS)
    ap.add_argument("--board", default="pico2bsd")
    ap.add_argument("--label", default="SSH")
    args = ap.parse_args()
    label = args.label
    tag = label.lower()
    if args.fw is None:
        args.fw = HERE / "build" / f"freebsd-{tag}.elf"
    log = HERE / "build" / f"test_freebsd_{tag}.log"
    errlog = HERE / "build" / f"test_freebsd_{tag}.stderr.log"
    if not args.fw.exists():
        raise SystemExit(f"missing firmware {args.fw} (run ./freebsd/build_ssh.sh or ./freebsd/build_final.sh)")
    if shutil.which("ssh") is None or shutil.which("setsid") is None:
        raise SystemExit("OpenSSH client and setsid are required")

    log.parent.mkdir(parents=True, exist_ok=True)
    port = free_port()
    board_tmp = Path(f"/tmp/opencode/pico2bsd-{tag}-board.yaml")
    board_tmp.parent.mkdir(parents=True, exist_ok=True)
    board_tmp.write_text(args.boards.read_text().replace(
        "127.0.0.1:2222=10.0.2.15:22",
        f"127.0.0.1:{port}=10.0.2.15:22"))
    askpass = Path(f"/tmp/opencode/pico2bsd-{tag}-askpass.sh")
    askpass.write_text("#!/bin/sh\necho freebsd\n")
    askpass.chmod(0o755)

    logf = open(log, "wb")
    errf = open(errlog, "wb")
    proc = subprocess.Popen([
        str(args.sim), "-boards", str(board_tmp), "-board", args.board,
        "-fw", str(args.fw), "-seconds", "120", "-wall-timeout", "120s",
        "-log-format", "text",
        "-input", "uname\n", "-input-at", "200ms",
    ], stdout=logf, stderr=errf)
    ok = True
    try:
        deadline = time.monotonic() + 45
        booted = False
        while time.monotonic() < deadline:
            data = log.read_bytes()
            if b"rp2350: sshd listening on 10.0.2.15:22" in data:
                booted = True
                break
            if proc.poll() is not None:
                break
            time.sleep(0.05)
        if not booted:
            print(f"FAIL: {label} sshd did not start listening", file=sys.stderr)
            ok = False
        else:
            time.sleep(0.2)
            rc, out, err = run_ssh(port,
                "uname -a; cat /hello.txt; ls; ifconfig; "
                "echo test-file > /etc/motd; cat /etc/motd; "
                "mkdir /tmp; echo ok > /tmp/f; cat /tmp/f; "
                "rm /tmp/f; cat /tmp/f; usb", askpass)
            rc_i, out_i, err_i = run_ssh_interactive(
                port,
                "echo interactive-ok\n"
                "ps\nvmstat\nsysctl\narp\nroute\nnetstat\n"
                "ntp\nverbose\ndmesg\ntrace\nlabs\n"
                "ifconfig -a\nifconfig lo0\n"
                "dns app.lan\n"
                "echo mv-ok > /mvsrc\ndf\nmv /mvsrc /mvdst\n"
                "cat /mvdst\n"
                "route add 10.9.0.0/16 10.0.2.2\nroute\n"
                "route del 10.9.0.0/16 10.0.2.2\n"
                "exit\n", askpass)
            key_src = HERE / "scripts" / "ssh_test_key"
            key_tmp = Path("/tmp/opencode/ssh_test_key")
            if key_src.exists():
                key_tmp.write_bytes(key_src.read_bytes())
                key_tmp.chmod(0o600)
                rc_k, out_k, err_k = run_ssh_key(
                    port, "whoami; cat /hello.txt", key_tmp)
            else:
                rc_k, out_k, err_k = 255, "", "missing key fixture"
            checks = [
                ("ssh exec exit status", rc == 0, f"rc={rc} err={err[-300:]!r}"),
                ("core0 FreeBSD uname", "FreeBSD 15.2-RELEASE-p0 RP2350" in out, out),
                ("core0/core1 split line", "core0=FreeBSD kernel+SSH core1=CYW43439 raw bridge" in out, out),
                ("cat /hello.txt via FreeBSD VFS", "hello from FreeBSD ramfs" in out, out),
                ("ls ramfs", "hello.txt" in out and "created.txt" in out, out),
                ("ifconfig et0", "et0:" in out and "10.0.2.15" in out and
                 "dhcp leased" in out, out),
                ("core1 Wi-Fi SSID", "Test Network" in out, out),
                ("shell ramfs write/read", "test-file" in out, out),
                ("shell mkdir/rm", "ok" in out and "cat: /tmp/f" in out, out),
                ("usb CDC ACM console", "usb: cdc-acm configured=1" in out and
                 "rx=6" in out, out),
                ("ssh interactive shell", rc_i == 0 and "interactive-ok" in out_i,
                 f"rc={rc_i} out={out_i[-300:]!r} err={err_i[-300:]!r}"),
                ("shell teaching commands", rc_i == 0 and
                 "kern.osrelease=15.2-RELEASE-p0" in out_i and
                 "10.0.2.2" in out_i and "et0: in=" in out_i and
                 "ntp: 10.0.2.2:123 reply 48 bytes" in out_i and
                 "inet: ip=" in out_i and
                 "Teaching labs:" in out_i and "execve(59)" in out_i and
                 "kern.bootverbose=" in out_i and "rp2350: SysTick" in out_i and
                 "lo0: flags=8049" in out_i and "127.0.0.1" in out_i and
                 "dns: app.lan -> 10.0.2.2" in out_i and
                 "10.9.0.0/16 via 10.0.2.2 et0" in out_i and
                 "ramfs:" in out_i and "namemax 255" in out_i and
                 "mv-ok" in out_i and
                 "net.inet.tcp.sendspace=16384" in out_i and
                 "net.inet.tcp.recvspace=32768" in out_i and
                 "tcp_rexmit=" in out_i,
                 f"rc={rc_i} out={out_i[-1500:]!r} err={err_i[-300:]!r}"),
                ("ssh publickey auth", rc_k == 0 and "root" in out_k and
                 "hello from FreeBSD ramfs" in out_k,
                 f"rc={rc_k} out={out_k[-300:]!r} err={err_k[-300:]!r}"),
            ]
            for name, good, detail in checks:
                print(f"{'ok' if good else 'FAIL'}: {name}")
                if not good:
                    ok = False
                    print(f"  detail: {detail}")
        console = log.read_text(errors="replace")
        for needle in [
            "rp2350: VFS/ramfs/syscall/userland self-test passed",
            "rp2350: mbuf/socket/netinet loopback self-test passed",
            "rp2350: DHCP lease 10.0.2.15 mask 255.255.255.0 "
            "gw 10.0.2.2",
            "rp2350: et0: UDP/NTP self-test passed",
            "rp2350: locking/sleepqueue/callout self-test passed",
            "rp2350: SysTick 100 Hz kernel clock enabled",
            "rp2350: SysTick/PendSV ticks=",
            "rp2350: sshd listening on 10.0.2.15:22",
            "rp2350: usb: CDC ACM console attached",
            "rp2350: TCP retransmit/stress self-test passed",
            "pico2bsd# uname",
            "core0=FreeBSD kernel+SSH core1=CYW43439 raw bridge",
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
        print(f"logs: {log} {errlog}", file=sys.stderr)
        sys.exit(1)
    print(f"{label} OK")


if __name__ == "__main__":
    main()
