#!/usr/bin/env python3
"""Test the SafeBand wristband from a computer, before the Android app exists.

    pip install bleak
    python tools/safeband_cli.py scan
    python tools/safeband_cli.py play 0
    python tools/safeband_cli.py upload 0 data/clips/0.wav
    python tools/safeband_cli.py volume 70 | stop | findme | beep | led 4 5 | status

The first connection asks the operating system to pair: enter the band's PIN.
See docs/BLE_PROTOCOL.md for the protocol.
"""
import argparse
import asyncio
import struct
import sys
import zlib

from bleak import BleakClient, BleakScanner

BASE = "5afeba4d-{}-4c2a-9a8e-0a1b2c3d4e5f"
SERVICE = BASE.format("0001")
COMMAND = BASE.format("0002")
STATUS = BASE.format("0003")
UPLOAD = BASE.format("0004")
INFO = BASE.format("0005")

RESULTS = ["Ok", "BadRequest", "TooLarge", "NoSpace", "BadOffset", "BadChecksum",
           "BadFormat", "IoError", "NotFound", "Busy"]


def decode_status(b: bytes) -> str:
    ver, flags, clip, vol, batt, res, op, _, mask, up = struct.unpack("<8BII", b[:16])
    names = ["playing", "uploading", "low-battery", "find-me", "led-forced"]
    f = [n for i, n in enumerate(names) if flags & (1 << i)]
    clips = [i for i in range(32) if mask & (1 << i)]
    return (f"v{ver} flags={f} clip={'-' if clip == 255 else clip} volume={vol} "
            f"battery={'?' if batt == 255 else str(batt) + '%'} last=0x{op:02x}:"
            f"{RESULTS[res] if res < len(RESULTS) else res} clips={clips} upload={up}")


async def find(name_or_addr):
    if name_or_addr:
        return name_or_addr
    print("scanning...")
    devs = await BleakScanner.discover(timeout=5.0, service_uuids=[SERVICE])
    if not devs:
        sys.exit("no SafeBand found")
    print(f"using {devs[0].name} {devs[0].address}")
    return devs[0].address


async def main():
    p = argparse.ArgumentParser()
    p.add_argument("--device", help="address (default: first band found)")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("scan")
    sub.add_parser("status")
    sub.add_parser("stop")
    sub.add_parser("findme")
    sub.add_parser("beep")
    s = sub.add_parser("play"); s.add_argument("id", type=int)
    s = sub.add_parser("delete"); s.add_argument("id", type=int)
    s = sub.add_parser("volume"); s.add_argument("percent", type=int)
    s = sub.add_parser("led"); s.add_argument("pattern", type=int); s.add_argument("seconds", type=int, nargs="?", default=0)
    s = sub.add_parser("upload"); s.add_argument("id", type=int); s.add_argument("wav")
    a = p.parse_args()

    if a.cmd == "scan":
        for d in await BleakScanner.discover(timeout=5.0, service_uuids=[SERVICE]):
            print(d.name, d.address)
        return

    addr = await find(a.device)
    async with BleakClient(addr) as c:
        try:
            await c.pair()
        except Exception as e:  # some platforms pair on first secure write instead
            print(f"(pair: {e})")
        status_q: asyncio.Queue = asyncio.Queue()
        await c.start_notify(STATUS, lambda _, d: status_q.put_nowait(bytes(d)))

        async def cmd(payload: bytes):
            await c.write_gatt_char(COMMAND, payload, response=True)
            print(decode_status(await asyncio.wait_for(status_q.get(), 5)))

        if a.cmd == "status":
            print((await c.read_gatt_char(INFO)).decode())
            await cmd(b"\x07")
        elif a.cmd == "play":
            await cmd(bytes([1, a.id]))
        elif a.cmd == "stop":
            await cmd(b"\x02")
        elif a.cmd == "volume":
            await cmd(bytes([3, a.percent]))
        elif a.cmd == "led":
            await cmd(bytes([4, a.pattern & 0xFF, a.seconds]))
        elif a.cmd == "findme":
            await cmd(b"\x05")
        elif a.cmd == "delete":
            await cmd(bytes([6, a.id]))
        elif a.cmd == "beep":
            await cmd(b"\x08")
        elif a.cmd == "upload":
            data = open(a.wav, "rb").read()
            await c.write_gatt_char(UPLOAD, struct.pack("<BBI", 1, a.id, len(data)), response=True)
            print("begin:", decode_status(await asyncio.wait_for(status_q.get(), 5)))
            chunk = max(20, c.mtu_size - 3 - 5)
            for off in range(0, len(data), chunk):
                await c.write_gatt_char(UPLOAD, struct.pack("<BI", 2, off) + data[off:off + chunk], response=True)
                print(f"\r{off + chunk if off + chunk < len(data) else len(data)}/{len(data)} bytes", end="")
            print()
            while not status_q.empty():
                status_q.get_nowait()
            await c.write_gatt_char(UPLOAD, struct.pack("<BI", 3, zlib.crc32(data)), response=True)
            print("end:", decode_status(await asyncio.wait_for(status_q.get(), 10)))


if __name__ == "__main__":
    asyncio.run(main())
