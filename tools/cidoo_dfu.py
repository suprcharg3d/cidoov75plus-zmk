#!/usr/bin/env python3
"""
Fast MCUboot DFU updater for CIDOO V75 Plus over USB CDC-ACM or Bluetooth LE (mcumgr SMP).

USB mode: zero external dependencies (Python stdlib only).
BLE mode (--ble): uses bleak (CoreBluetooth on macOS, BlueZ on Linux).

Usage:
    python3 tools/cidoo_dfu.py --port /dev/cu.usbmodem21701 list
    python3 tools/cidoo_dfu.py --port /dev/cu.usbmodem21701 upload build/zephyr/zmk.signed.bin --test --reset
    .venv/bin/python3 tools/cidoo_dfu.py --ble list
    .venv/bin/python3 tools/cidoo_dfu.py --ble upload build/zephyr/zmk.signed.bin --test --reset
"""

import argparse
import asyncio
import hashlib
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import restore_original as smp

IMG_MGMT_STATE = 0
IMG_MGMT_UPLOAD = 1
OS_MGMT_RESET = 5
OS_MGMT_PARAMS = 6
DEFAULT_CHUNK = 420
CHUNK_SPARE = 64

SMP_SVC_UUID = "8d53dc1d-1db7-4cd3-868b-8a527460aa84"
SMP_CHR_UUID = "da2e7828-fbce-4e01-ae9e-261174997c48"
BAT_CHR_UUID = "00002a19-0000-1000-8000-00805f9b34fb"


def cbor_decode_any(data, offset=0):
    """Minimal RFC 8949 decoder supporting uint, nint, bstr, tstr, array, map, bool/null."""
    if offset >= len(data):
        raise ValueError("unexpected end of CBOR")
    ib = data[offset]
    major = ib >> 5
    minor = ib & 0x1F
    offset += 1

    if major == 7:
        if minor == 20:
            return False, offset
        if minor == 21:
            return True, offset
        if minor in (22, 23):
            return None, offset
        raise ValueError(f"unsupported CBOR simple {minor}")

    if minor == 31:
        if major == 4:
            arr = []
            while data[offset] != 0xFF:
                v, offset = cbor_decode_any(data, offset)
                arr.append(v)
            return arr, offset + 1
        if major == 5:
            mp = {}
            while data[offset] != 0xFF:
                k, offset = cbor_decode_any(data, offset)
                v, offset = cbor_decode_any(data, offset)
                mp[k] = v
            return mp, offset + 1
        raise ValueError(f"indefinite length not supported for major {major}")

    val, offset = smp._cbor_decode_arg(data, offset, minor)
    if major == 0:
        return val, offset
    if major == 1:
        return -1 - val, offset
    if major == 2:
        return data[offset:offset + val], offset + val
    if major == 3:
        return data[offset:offset + val].decode("utf-8", errors="replace"), offset + val
    if major == 4:
        arr = []
        for _ in range(val):
            v, offset = cbor_decode_any(data, offset)
            arr.append(v)
        return arr, offset
    if major == 5:
        mp = {}
        for _ in range(val):
            k, offset = cbor_decode_any(data, offset)
            v, offset = cbor_decode_any(data, offset)
            mp[k] = v
        return mp, offset
    if major == 6:
        return cbor_decode_any(data, offset)
    raise ValueError(f"unsupported CBOR major {major}")


def image_hash(data):
    if len(data) < 32 or struct.unpack_from("<I", data, 0)[0] != 0x96F3B83D:
        raise ValueError("Not a valid MCUboot signed image (missing 0x96F3B83D magic)")
    hdr_size, = struct.unpack_from("<H", data, 8)
    img_size, = struct.unpack_from("<I", data, 12)
    return hashlib.sha256(data[:hdr_size + img_size]).digest()


class DfuClient:
    def __init__(self, port):
        self.client = smp.SMPClient(port)
        self.client.open()

    def close(self):
        self.client.close()

    def request(self, op, group, cmd, pairs, timeout_s=2.0, retries=5):
        c = self.client
        payload = smp.cbor_encode_map(pairs)
        seq = c.seq
        hdr = smp.smp_build_header(op, 0, len(payload), group, seq, cmd)
        c.seq = (c.seq + 1) & 0xFF
        frames = smp.smp_serial_encode(hdr + payload)

        for attempt in range(1 + retries):
            c._rxbuf.clear()
            smp.termios.tcflush(c.fd, smp.termios.TCIFLUSH)
            if attempt > 0:
                # Reset uart_mcumgr line parser before re-sending
                os.write(c.fd, b"\n")
                time.sleep(0.02)
            for idx, frame in enumerate(frames):
                os.write(c.fd, frame)
                if idx + 1 < len(frames):
                    time.sleep(0.003)
            try:
                end = time.monotonic() + timeout_s
                while True:
                    raw = c._read_response(timeout_s=max(0.1, end - time.monotonic()))
                    if len(raw) > 6 and raw[6] == seq:
                        break
                break
            except TimeoutError:
                if attempt == retries:
                    raise
                time.sleep(0.15)

        _, _, length, _, _, _ = struct.unpack_from(">BBHHBB", raw, 0)
        body = raw[smp.SMP_HDR_SIZE:smp.SMP_HDR_SIZE + length]
        return cbor_decode_any(body)[0] if body else {}

    def chunk_size(self):
        try:
            r = self.request(smp.SMP_OP_READ_REQ, smp.SMP_GROUP_OS,
                             OS_MGMT_PARAMS, [], retries=0)
            buf = r.get("buf_size", 0)
            if r.get("rc", 0) == 0 and buf > CHUNK_SPARE:
                return max(DEFAULT_CHUNK, buf - CHUNK_SPARE)
        except Exception:
            pass
        return DEFAULT_CHUNK

    def images(self):
        r = self.request(smp.SMP_OP_READ_REQ, smp.SMP_GROUP_IMG, IMG_MGMT_STATE, [])
        return r.get("images", [])

    def upload(self, data):
        chunk = self.chunk_size()
        off = 0
        t0 = time.time()
        while off < len(data):
            pairs = [
                ("off", smp.cbor_encode_uint(off)),
                ("data", smp.cbor_encode_bstr(data[off:off + chunk])),
            ]
            if off == 0:
                pairs = [
                    ("image", smp.cbor_encode_uint(0)),
                    ("len", smp.cbor_encode_uint(len(data))),
                ] + pairs
            r = self.request(smp.SMP_OP_WRITE_REQ, smp.SMP_GROUP_IMG,
                             IMG_MGMT_UPLOAD, pairs,
                             timeout_s=30.0 if off == 0 else 2.0)
            if r.get("rc", 0) != 0:
                raise RuntimeError(f"upload failed at offset {off}: {r}")
            off = r.get("off", off + chunk)
            pct = 100 * off // len(data)
            print(f"\r  [{pct:3d}%] {off}/{len(data)} B", end="", flush=True)
        dt = time.time() - t0
        print(f"\r  [100%] {len(data)} B in {dt:.1f}s ({len(data) / dt / 1024:.1f} KB/s)")

    def set_state(self, hash_bytes, confirm):
        pairs = [("confirm", b"\xf5" if confirm else b"\xf4")]
        if hash_bytes is not None:
            pairs.insert(0, ("hash", smp.cbor_encode_bstr(hash_bytes)))
        r = self.request(smp.SMP_OP_WRITE_REQ, smp.SMP_GROUP_IMG, IMG_MGMT_STATE, pairs)
        if r.get("rc", 0) != 0:
            raise RuntimeError(f"set_state failed: {r}")
        return r.get("images", [])

    def reset(self):
        try:
            self.request(smp.SMP_OP_WRITE_REQ, smp.SMP_GROUP_OS, OS_MGMT_RESET,
                         [], timeout_s=2.0, retries=0)
        except TimeoutError:
            pass


class BleDfuClient(DfuClient):
    """MCUmgr SMP DFU over Bluetooth LE (macOS CoreBluetooth / bleak)."""

    WINDOW = 2
    RETRIES = 5

    def __init__(self, name_filter="CIDOO"):
        self.name_filter = name_filter.upper()
        self.seq = 0
        self._rx = bytearray()
        self.loop = asyncio.new_event_loop()
        self.frames = None
        self.client = None
        self.loop.run_until_complete(self._connect())

    async def _connect(self):
        from bleak import BleakClient, BleakScanner
        self.frames = asyncio.Queue()
        target = None

        if sys.platform == "darwin":
            from CoreBluetooth import CBUUID
            from bleak.backends.corebluetooth.CentralManagerDelegate import CentralManagerDelegate
            from bleak.backends.device import BLEDevice

            delegate = CentralManagerDelegate()
            await delegate.wait_until_ready()
            periphs = delegate.central_manager.retrieveConnectedPeripheralsWithServices_(
                [CBUUID.UUIDWithString_(SMP_SVC_UUID)]
            )
            for p in periphs:
                pname = p.name() or ""
                if self.name_filter in pname.upper():
                    target = BLEDevice(p.identifier().UUIDString(), pname, (p, delegate))
                    break

        if target is None:
            devs = await BleakScanner.discover(timeout=5.0)
            for d in devs:
                if d.name and self.name_filter in d.name.upper():
                    target = d
                    break

        if target is None:
            raise RuntimeError(f"No BLE device matching '{self.name_filter}' with SMP service found")

        self.client = BleakClient(target)
        await self.client.connect()
        try:
            bat = await self.client.read_gatt_char(BAT_CHR_UUID)
            print(f"BLE connected: {target.name} (MTU={self.client.mtu_size}, Battery={bat[0]}%)")
        except Exception:
            print(f"BLE connected: {target.name} (MTU={self.client.mtu_size})")
        await self.client.start_notify(SMP_CHR_UUID, self._on_notify)

    def _on_notify(self, _char, data):
        self._rx.extend(data)
        while len(self._rx) >= 8:
            length, = struct.unpack_from(">H", self._rx, 2)
            if len(self._rx) < 8 + length:
                return
            frame = bytes(self._rx[:8 + length])
            del self._rx[:8 + length]
            self.frames.put_nowait(frame)

    def close(self):
        if self.client:
            try:
                self.loop.run_until_complete(self.client.disconnect())
            except Exception:
                pass
            self.client = None
        self.loop.close()

    async def _send(self, op, group, cmd, pairs):
        body = smp.cbor_encode_map(pairs)
        seq = self.seq & 0xFF
        self.seq = (self.seq + 1) & 0xFF
        frame = smp.smp_build_header(op, 0, len(body), group, seq, cmd) + body
        mtu_chunk = max(20, (self.client.mtu_size or 23) - 3)
        for i in range(0, len(frame), mtu_chunk):
            await self.client.write_gatt_char(
                SMP_CHR_UUID, frame[i:i + mtu_chunk], response=False
            )
        return seq

    def request(self, op, group, cmd, pairs, timeout_s=5.0, retries=RETRIES):
        return self.loop.run_until_complete(
            self._request(op, group, cmd, pairs, timeout_s, retries)
        )

    async def _request(self, op, group, cmd, pairs, timeout_s, retries):
        for attempt in range(1 + retries):
            while not self.frames.empty():
                self.frames.get_nowait()
            seq = await self._send(op, group, cmd, pairs)
            try:
                end = time.monotonic() + timeout_s
                while True:
                    frame = await asyncio.wait_for(
                        self.frames.get(), max(0.1, end - time.monotonic())
                    )
                    if frame[6] == seq:
                        body = frame[8:]
                        return cbor_decode_any(body)[0] if body else {}
            except asyncio.TimeoutError:
                if attempt == retries:
                    raise TimeoutError("no SMP reply over BLE")

    def upload(self, data):
        chunk = self.chunk_size()
        self.loop.run_until_complete(self._upload(data, chunk))

    async def _upload(self, data, chunk):
        while not self.frames.empty():
            self.frames.get_nowait()
        size = len(data)
        t0 = time.time()
        acked = 0
        nxt = 0
        inflight = {}
        silent = 0
        first = True

        while acked < size:
            window = 1 if first else self.WINDOW
            while len(inflight) < window and nxt < size:
                pairs = [
                    ("off", smp.cbor_encode_uint(nxt)),
                    ("data", smp.cbor_encode_bstr(data[nxt:nxt + chunk])),
                ]
                if nxt == 0:
                    pairs = [
                        ("image", smp.cbor_encode_uint(0)),
                        ("len", smp.cbor_encode_uint(size)),
                    ] + pairs
                seq = await self._send(smp.SMP_OP_WRITE_REQ, smp.SMP_GROUP_IMG,
                                       IMG_MGMT_UPLOAD, pairs)
                inflight[seq] = min(nxt + chunk, size)
                nxt = inflight[seq]

            try:
                frame = await asyncio.wait_for(
                    self.frames.get(), 30.0 if first else 5.0
                )
            except asyncio.TimeoutError:
                silent += 1
                if silent > self.RETRIES:
                    raise TimeoutError("BLE upload timed out")
                inflight.clear()
                nxt = acked
                continue

            silent = 0
            seq = frame[6]
            reply, _ = cbor_decode_any(frame[8:])
            if reply.get("rc", 0) != 0:
                raise RuntimeError(f"BLE upload refused at offset {acked}: {reply}")
            off = reply.get("off", acked)
            acked = max(acked, off)
            inflight.pop(seq, None)
            if off < nxt and not inflight:
                nxt = acked
            first = False
            pct = 100 * acked // size
            print(f"\r  [{pct:3d}%] {acked}/{size} B", end="", flush=True)

        dt = time.time() - t0
        print(f"\r  [100%] {size} B in {dt:.1f}s ({size / dt / 1024:.1f} KB/s)")


def print_images(imgs):
    for img in imgs:
        flags = []
        if img.get("active"):
            flags.append("active")
        if img.get("bootable"):
            flags.append("bootable")
        if img.get("confirmed"):
            flags.append("confirmed")
        if img.get("pending"):
            flags.append("pending")
        if img.get("permanent"):
            flags.append("permanent")
        h = img.get("hash", b"").hex()
        print(f"  slot {img.get('slot')}: v{img.get('version', '?')} [{', '.join(flags)}] hash={h[:16]}...")


def main():
    p = argparse.ArgumentParser(description="CIDOO V75 Plus MCUboot USB/BLE DFU tool")
    p.add_argument("--port", help="mcumgr CDC-ACM port (e.g. /dev/cu.usbmodem21701)")
    p.add_argument("--ble", action="store_true", help="Use Bluetooth LE SMP transport")
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("list", help="List MCUboot image slots")
    up = sub.add_parser("upload", help="Upload signed zmk.signed.bin to slot 1")
    up.add_argument("firmware", help="Path to zmk.signed.bin")
    up.add_argument("--test", action="store_true", help="Mark slot 1 for test swap")
    up.add_argument("--confirm", action="store_true", help="Mark slot 1 permanent")
    up.add_argument("--reset", action="store_true", help="Reset keyboard after upload")

    cf = sub.add_parser("confirm", help="Confirm active (or specified hash) image")
    cf.add_argument("hash", nargs="?", help="Optional hex hash")
    sub.add_parser("reset", help="Reboot keyboard")

    args = p.parse_args()
    if not args.ble and not args.port:
        p.error("Specify --port <device> or --ble")

    dfu = BleDfuClient() if args.ble else DfuClient(args.port)
    try:
        if args.cmd == "list":
            print_images(dfu.images())
        elif args.cmd == "upload":
            with open(args.firmware, "rb") as f:
                data = f.read()
            h = image_hash(data)
            print(f"Uploading {args.firmware} ({len(data)} B, hash={h.hex()[:16]}...)...")
            dfu.upload(data)
            if args.confirm:
                print("Marking slot 1 permanent...")
                print_images(dfu.set_state(h, confirm=True))
            elif args.test:
                print("Marking slot 1 for test swap...")
                print_images(dfu.set_state(h, confirm=False))
            if args.reset:
                print("Resetting keyboard...")
                dfu.reset()
        elif args.cmd == "confirm":
            h = bytes.fromhex(args.hash) if args.hash else None
            print_images(dfu.set_state(h, confirm=True))
        elif args.cmd == "reset":
            dfu.reset()
    finally:
        dfu.close()


if __name__ == "__main__":
    main()
