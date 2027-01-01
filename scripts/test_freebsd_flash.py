#!/usr/bin/env python3
"""Verify flash key provisioning, host key generation and persistence.

Creates a raw flash image with a provisioned authorized_keys slot, boots the
final image with that flash backing file, authenticates with the provisioned
key, verifies the generated ECDSA host key lands in flash, then reboots with
the same flash and checks the host key is reused without a flash write.
"""
import argparse
import hashlib
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_freebsd_ssh import free_port, run_ssh_key

HERE = Path(__file__).resolve().parent.parent
DEFAULT_SIM = HERE.parent / "rp2350sim" / "rp2350sim"
DEFAULT_FW = HERE / "build" / "freebsd.elf"
BOARDS = HERE / "boards" / "pico2bsd.yaml"
MAGIC = 0x50425344
SLOT_AUTHORIZED = 0x3fe000
SLOT_HOSTKEY = 0x3ff000


def slot_magic_ok(flash: bytes, offset: int) -> bool:
    return int.from_bytes(flash[offset:offset + 4], "little") == MAGIC


def slot_len(flash: bytes, offset: int) -> int:
    return int.from_bytes(flash[offset + 4:offset + 8], "little")


def start_sim(sim, fw, board_yaml, flash, log, err, expects):
    logf = open(log, "wb")
    errf = open(err, "wb")
    argv = [
        str(sim), "-boards", str(board_yaml), "-board", "pico2bsd",
        "-fw", str(fw), "-flash", str(flash), "-seconds", "120",
        "-wall-timeout", "60s", "-log-format", "text",
    ]
    for expect in expects:
        argv += ["-expect", expect]
    argv += ["-stop-on-expect"]
    proc = subprocess.Popen(argv, stdout=logf, stderr=errf)
    return proc, logf, errf


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sim", type=Path, default=DEFAULT_SIM)
    ap.add_argument("--fw", type=Path, default=DEFAULT_FW)
    ap.add_argument("--boards", type=Path, default=BOARDS)
    args = ap.parse_args()
    if not args.fw.exists():
        raise SystemExit(f"missing firmware {args.fw} (run ./build.sh first)")
    for tool in ("ssh-keygen", "ssh"):
        if shutil.which(tool) is None:
            raise SystemExit(f"{tool} not found")

    work = Path(tempfile.mkdtemp(prefix="pico2bsd-flash-", dir="/tmp/opencode"))
    try:
        key = work / "provision_test_key"
        subprocess.run([
            "ssh-keygen", "-q", "-t", "rsa", "-b", "2048", "-N", "",
            "-C", "flash-provision-test", "-f", str(key),
        ], check=True)
        flash = work / "flash.bin"
        subprocess.run([
            sys.executable, str(HERE / "scripts" / "provision_keys.py"),
            "--flash", str(flash), "--size", "4M",
            "--authorized-key", str(key) + ".pub",
        ], check=True)
        data = flash.read_bytes()
        if len(data) != 4 * 1024 * 1024:
            raise SystemExit(f"unexpected flash image size {len(data)}")
        if not slot_magic_ok(data, SLOT_AUTHORIZED) or \
                slot_len(data, SLOT_AUTHORIZED) == 0:
            raise SystemExit("authorized_keys slot not provisioned")

        port = free_port()
        board = work / "board.yaml"
        board.write_text(args.boards.read_text().replace(
            "127.0.0.1:2222=10.0.2.15:22",
            f"127.0.0.1:{port}=10.0.2.15:22"))
        askpass = work / "askpass.sh"

        log1, err1 = work / "boot1.log", work / "boot1.err"
        proc, logf, errf = start_sim(
            args.sim, args.fw, board, flash, log1, err1,
            ["rp2350: sshd connection closed"])
        try:
            deadline = time.monotonic() + 45
            while time.monotonic() < deadline:
                if b"rp2350: sshd listening on 10.0.2.15:22" in log1.read_bytes():
                    break
                if proc.poll() is not None:
                    break
                time.sleep(0.05)
            else:
                raise SystemExit("first boot: sshd did not start")
            if proc.poll() is not None:
                raise SystemExit("first boot exited before SSH test")
            time.sleep(0.2)
            rc, out, err = run_ssh_key(
                port, "whoami; cat /hello.txt; cat /etc/authorized_keys", key)
            if rc != 0 or "root" not in out or \
                    "hello from FreeBSD ramfs" not in out or \
                    "flash-provision-test" not in out:
                raise SystemExit(
                    f"provisioned key auth failed rc={rc} out={out!r} err={err!r}")
            try:
                proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait(timeout=5)
                raise SystemExit("first boot did not exit after SSH close")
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
        log1_text = log1.read_text(errors="replace")
        err1_text = err1.read_text(errors="replace")
        for needle in (
            "rp2350: loaded authorized_keys from flash",
            "rp2350: sshd: generated ECDSA P-256 host key",
            "saved to flash",
            "flash saved",
        ):
            if needle not in log1_text and needle not in err1_text:
                raise SystemExit(f"first boot log missing {needle!r}")
        flash1 = flash.read_bytes()
        if not slot_magic_ok(flash1, SLOT_HOSTKEY) or \
                slot_len(flash1, SLOT_HOSTKEY) == 0:
            raise SystemExit("host key slot was not written to flash")
        hostkey1 = flash1[SLOT_HOSTKEY:SLOT_HOSTKEY + 4096]
        hostkey_hash = hashlib.sha256(hostkey1).hexdigest()
        if "writes=0" in err1_text:
            raise SystemExit("first boot reported no flash writes")

        # Second boot: same flash image must reuse the host key and not rewrite.
        log2, err2 = work / "boot2.log", work / "boot2.err"
        proc, logf, errf = start_sim(
            args.sim, args.fw, board, flash, log2, err2,
            ["rp2350: sshd: using flash-persisted host key"])
        try:
            try:
                proc.wait(timeout=45)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait(timeout=5)
                raise SystemExit("second boot did not reach persisted host key")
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
        log2_text = log2.read_text(errors="replace")
        err2_text = err2.read_text(errors="replace")
        if "rp2350: sshd: using flash-persisted host key" not in log2_text:
            raise SystemExit("second boot did not reuse flash host key")
        if "generated ECDSA" in log2_text:
            raise SystemExit("second boot regenerated the host key")
        if "writes=0" not in err2_text:
            raise SystemExit("second boot performed unexpected flash writes")
        flash2 = flash.read_bytes()
        hostkey2 = flash2[SLOT_HOSTKEY:SLOT_HOSTKEY + 4096]
        if hashlib.sha256(hostkey2).hexdigest() != hostkey_hash:
            raise SystemExit("host key slot changed across reboot")
        if not slot_magic_ok(flash2, SLOT_AUTHORIZED):
            raise SystemExit("authorized_keys slot lost across reboot")
        print("ok: provisioned authorized_keys auth")
        print("ok: ECDSA P-256 host key generated and persisted")
        print("ok: reboot reused host key with writes=0")
        print("Flash key persistence OK")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
