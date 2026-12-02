#!/usr/bin/env python3
"""End-to-end srr_udp smoke test for sid_console <-> sid_emu."""

import socket
import struct
import subprocess
import time


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def srr_pack(mtype: int, svc: int, op: int, payload: bytes = b"", tid: int = 1) -> bytes:
    hdr = struct.pack("<IHHHHHHIQI", 0x53525231, 1, mtype, 0, svc, op, 0, 0, tid, len(payload))
    body = hdr + payload
    return body + struct.pack("<H", crc16(body))


def srr_unpack(dgram: bytes):
    assert crc16(dgram[:-2]) == struct.unpack("<H", dgram[-2:])[0], "bad CRC-16"
    magic, ver, mtype, _flags, svc, op, _res, _sess, tid, plen = struct.unpack("<IHHHHHHIQI", dgram[:32])
    assert magic == 0x53525231 and ver == 1
    return mtype, svc, op, tid, dgram[32 : 32 + plen]


def main():
    emu = subprocess.Popen(
        ["./build/sid_emu", "--no-audio", "--ntsc", "-p", "18893", "--ui-port", "19103"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    time.sleep(0.1)
    con = subprocess.Popen(
        ["./build/sid_console", "19103", "--sid-port", "18893"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    time.sleep(0.15)

    try:
        ui = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        ui.settimeout(0.35)
        sid = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sid.settimeout(0.35)

        def ui_send(ev_type: int, x: int = 0, y: int = 0, code: int = 0, mods: int = 0):
            pkt = struct.pack("<BBHhhHH", 0x49, ev_type, 0, x, y, code, mods)
            ui.sendto(srr_pack(5, 0x0060, 0x0001, pkt), ("127.0.0.1", 19103))
            chunks = []
            while True:
                try:
                    d, _ = ui.recvfrom(2048)
                    _, svc, op, _, pay = srr_unpack(d)
                    assert svc == 0x0060 and op == 0x0002
                    chunks.append(pay)
                except socket.timeout:
                    break
            return chunks

        # 1. EXPOSE returns 4 chunks and does NOT blast sid_emu
        chunks = ui_send(6)
        assert len(chunks) == 4, f"expected 4 EXPOSE chunks, got {len(chunks)}"
        ui_send(7)

        sid.sendto(srr_pack(2, 0x0050, 0x0005, b"", tid=10), ("127.0.0.1", 18893))
        _, _, _, _, regs0 = srr_unpack(sid.recvfrom(512)[0])
        assert regs0 == b"\x00" * 25, "sid_emu should remain silent after EXPOSE"

        # 2. Ctrl+Shift+R (browser hard reload) must NOT trigger a note
        ui_send(4, code=ord("R"), mods=3)
        ui_send(7)
        sid.sendto(srr_pack(2, 0x0050, 0x0005, b"", tid=11), ("127.0.0.1", 18893))
        _, _, _, _, regs0 = srr_unpack(sid.recvfrom(512)[0])
        assert regs0 == b"\x00" * 25, "Ctrl+Shift+R must not gate a voice"

        # 3. Pressing Z gates Chip 1 (0x0050) Voice 1
        ui_send(4, code=ord("Z"))
        ui_send(7)
        time.sleep(0.05)
        sid.sendto(srr_pack(2, 0x0050, 0x0005, b"", tid=12), ("127.0.0.1", 18893))
        _, svc, _, tid, regs0 = srr_unpack(sid.recvfrom(512)[0])
        assert svc == 0x0050 and tid == 12 and (regs0[4] & 0x01) == 1
        ui_send(5, code=ord("Z"))
        ui_send(7)

        # 4. Clicking CHIP 1 (x=70, y=20) switches to Chip 2 (0x0051); Q gates it
        ui_send(1, x=70, y=20, code=1)
        ui_send(3, x=70, y=20, code=0)
        ui_send(7)
        ui_send(4, code=ord("Q"))
        ui_send(7)
        time.sleep(0.05)
        sid.sendto(srr_pack(2, 0x0051, 0x0005, b"", tid=13), ("127.0.0.1", 18893))
        _, svc, _, tid, regs1 = srr_unpack(sid.recvfrom(512)[0])
        assert svc == 0x0051 and tid == 13 and (regs1[4] & 0x01) == 1

        # 5. IDENTIFY (0x0014) reports [headless=0, 6 chips, 3 voices, ntsc=1]
        sid.sendto(srr_pack(2, 0x0050, 0x0014, b"", tid=14), ("127.0.0.1", 18893))
        _, _, _, _, info = srr_unpack(sid.recvfrom(512)[0])
        assert list(info) == [0, 6, 3, 1], f"unexpected IDENTIFY: {list(info)}"

        print("test_e2e passed (EXPOSE + Ctrl+Shift+R guard + Chip1/Chip2 routing + IDENTIFY)")
    finally:
        con.terminate()
        emu.terminate()
        con.wait()
        emu.wait()


def test_hello_meter_and_flow_control():
    hm = subprocess.Popen(
        ["./build/hello_meter", "19104"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    time.sleep(0.1)
    try:
        ui = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        ui.settimeout(0.15)

        def recv_all():
            chunks = []
            while True:
                try:
                    d, _ = ui.recvfrom(2048)
                    _, svc, op, _, pay = srr_unpack(d)
                    assert svc == 0x0060 and op == 0x0002
                    chunks.append(pay)
                except socket.timeout:
                    break
            return chunks

        def send_in(ev_type: int, x: int = 0, y: int = 0, code: int = 0):
            pkt = struct.pack("<BBHhhHH", 0x49, ev_type, 0, x, y, code, 0)
            ui.sendto(srr_pack(5, 0x0060, 0x0001, pkt), ("127.0.0.1", 19104))

        # 1. EXPOSE returns full 233B frame; ACK clears in_flight
        send_in(6)
        chunks = recv_all()
        assert len(chunks) == 1 and len(chunks[0]) == 233, f"expected 233B EXPOSE, got {[len(c) for c in chunks]}"
        send_in(7)
        time.sleep(0.05)

        # 2. First drag emits 74B delta (slider + meter) and sets in_flight=1
        send_in(1, x=250, y=74, code=1)
        chunks = recv_all()
        assert len(chunks) == 1 and len(chunks[0]) == 74, f"expected 74B delta, got {[len(c) for c in chunks]}"

        # 3. Second drag WITHOUT ACK must be held back by lux_flow_t
        send_in(2, x=400, y=74, code=1)
        held = recv_all()
        assert len(held) == 0, f"expected 0 chunks before ACK, got {len(held)}"

        # 4. Sending ACK releases the pending dirty delta
        send_in(7)
        released = recv_all()
        assert len(released) == 1 and len(released[0]) == 74, f"expected 74B after ACK, got {[len(c) for c in released]}"

        print("test_e2e hello_meter + slow-ACK flow control passed (233B EXPOSE, 74B delta)")
    finally:
        hm.terminate()
        hm.wait()


if __name__ == "__main__":
    main()
    test_hello_meter_and_flow_control()
