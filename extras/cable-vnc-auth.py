#!/usr/bin/env python3
"""Cable-only VNC login go-between for macOS Screen Sharing.

macOS Screen Sharing only speaks the classic VNC password login (RFB security
type 2). wayvnc doesn't offer it. This listens on the USB cable address, asks the
computer for the VNC password the classic way, and only after a correct answer
connects it to the cable wayvnc instance (a unix socket, no TCP at all) and relays.

Password: first line of /etc/pi400kb/cable-vnc.passwd (classic VNC uses only the
first 8 characters). Set it with:  sudo pi400kb-cable-password
"""
import asyncio
import hmac
import os
import struct
import sys

from cryptography.hazmat.decrepit.ciphers.algorithms import TripleDES
from cryptography.hazmat.primitives.ciphers import Cipher, modes

# Every address: the cable address changes with the computer (10.254.64.1, or the address the
# computer's Internet Sharing gives). Only the cable can reach it: pi400kb-cable-guard drops
# port 5901 on every other interface, and the unit's RestrictNetworkInterfaces=usb0 does too.
LISTEN_HOSTS = os.environ.get("CABLE_VNC_ADDR", "0.0.0.0").split(",")
LISTEN_PORT = int(os.environ.get("CABLE_VNC_PORT", "5901"))
UPSTREAM = os.environ.get("CABLE_VNC_UPSTREAM", "/run/wayvnc-cable/rfb.sock")
PASSWORD_FILE = os.environ.get("CABLE_VNC_PASSWD", "/etc/pi400kb/cable-vnc.passwd")
HANDSHAKE_TIMEOUT = 20
FAIL_DELAY = 2.0          # slow down guessing; classic VNC passwords are short
MAX_CLIENTS = 4

_active = 0


def log(msg):
    print(msg, flush=True)


def read_password():
    with open(PASSWORD_FILE, "rb") as f:
        pw = f.readline().rstrip(b"\r\n")
    if not pw:
        raise ValueError("empty password")
    return pw


def vnc_des_response(password: bytes, challenge: bytes) -> bytes:
    """Classic VNC auth: DES-encrypt the 16-byte challenge with the password
    (first 8 bytes, zero padded) whose bits are reversed in every byte."""
    key = bytes(int(f"{b:08b}"[::-1], 2) for b in password[:8].ljust(8, b"\0"))
    # 3DES with K1=K2=K3 is single DES.
    enc = Cipher(TripleDES(key * 3), modes.ECB()).encryptor()
    return enc.update(challenge) + enc.finalize()


async def read_version(reader):
    v = await reader.readexactly(12)
    if not v.startswith(b"RFB ") or v[-1:] != b"\n":
        raise ValueError("not an RFB client")
    major, minor = int(v[4:7]), int(v[8:11])
    # Apple sends 003.889; treat anything >= 3.7 as 3.8-style negotiation.
    return (major, minor)


async def client_auth(reader, writer, password):
    writer.write(b"RFB 003.008\n")
    await writer.drain()
    major, minor = await read_version(reader)
    new_style = (major, minor) >= (3, 7)
    if new_style:
        writer.write(b"\x01\x02")            # one type offered: VNC password
        await writer.drain()
        chosen = (await reader.readexactly(1))[0]
        if chosen != 2:
            raise ValueError(f"client chose security type {chosen}")
    else:
        writer.write(struct.pack(">I", 2))
    challenge = os.urandom(16)
    writer.write(challenge)
    await writer.drain()
    answer = await reader.readexactly(16)
    ok = hmac.compare_digest(answer, vnc_des_response(password, challenge))
    if not ok:
        await asyncio.sleep(FAIL_DELAY)
        reason = b"Wrong password"
        writer.write(struct.pack(">I", 1) + (struct.pack(">I", len(reason)) + reason
                                              if (major, minor) >= (3, 8) else b""))
        await writer.drain()
        return False
    writer.write(struct.pack(">I", 0))
    await writer.drain()
    return True


async def upstream_open():
    ur, uw = await asyncio.open_unix_connection(UPSTREAM)
    await read_version(ur)
    uw.write(b"RFB 003.008\n")
    await uw.drain()
    n = (await ur.readexactly(1))[0]
    if n == 0:
        raise ValueError("upstream refused")
    types = await ur.readexactly(n)
    if 1 not in types:
        raise ValueError(f"upstream offers no 'none' login: {list(types)}")
    uw.write(b"\x01")
    await uw.drain()
    result = struct.unpack(">I", await ur.readexactly(4))[0]
    if result != 0:
        raise ValueError("upstream login failed")
    return ur, uw


async def pipe(src, dst):
    try:
        while True:
            data = await src.read(65536)
            if not data:
                break
            dst.write(data)
            await dst.drain()
    except (ConnectionError, asyncio.IncompleteReadError):
        pass
    finally:
        try:
            dst.close()
        except Exception:
            pass


async def handle(reader, writer):
    global _active
    peer = writer.get_extra_info("peername")
    if _active >= MAX_CLIENTS:
        writer.close()
        return
    _active += 1
    try:
        try:
            password = read_password()
        except (OSError, ValueError):
            log("no cable VNC password set (run: sudo pi400kb-cable-password); refusing")
            return
        try:
            ok = await asyncio.wait_for(client_auth(reader, writer, password), HANDSHAKE_TIMEOUT)
        except (asyncio.TimeoutError, asyncio.IncompleteReadError, ValueError, ConnectionError) as e:
            log(f"{peer}: handshake ended: {e.__class__.__name__}")
            return
        if not ok:
            log(f"{peer}: wrong password")
            return
        try:
            ur, uw = await asyncio.wait_for(upstream_open(), HANDSHAKE_TIMEOUT)
        except Exception as e:
            log(f"{peer}: desktop not reachable: {e}")
            return
        log(f"{peer}: connected")
        await asyncio.gather(pipe(reader, uw), pipe(ur, writer))
        log(f"{peer}: closed")
    finally:
        _active -= 1
        try:
            writer.close()
        except Exception:
            pass


async def main():
    server = await asyncio.start_server(handle, LISTEN_HOSTS, LISTEN_PORT)
    log(f"listening on {', '.join(LISTEN_HOSTS)} port {LISTEN_PORT} -> {UPSTREAM}")
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except OSError as e:
        # usb0 not up yet (cable unplugged): exit so systemd retries later.
        log(f"cannot listen yet: {e}")
        sys.exit(1)
