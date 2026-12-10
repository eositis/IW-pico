#!/usr/bin/env python3
"""Run the panel ROM and the $9000 program on a 6502.

The loader is executed as linked. A tiny stand-in for the Pico answers
the ACIA, and monitor entry points the panel calls are stubs. Reaching
$E003 is the Applesoft warm start the panel jumps to on exit.
"""

import os
import subprocess
import sys
import tempfile

from py65.devices.mpu6502 import MPU

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
PANEL = os.path.join(ROOT, "apple2", "panel")
CA65 = os.environ.get("CA65", "ca65")
LD65 = os.environ.get("LD65", "ld65")


def assemble():
    out = tempfile.mkdtemp(prefix="iw-panel-")
    subprocess.check_call(
        [CA65, "--cpu", "6502", "-o", os.path.join(out, "rom.o"),
         os.path.join(PANEL, "rom.s")])
    subprocess.check_call(
        [LD65, "-C", os.path.join(PANEL, "rom.cfg"),
         "-o", os.path.join(out, "panel_rom.bin"),
         os.path.join(out, "rom.o")])
    subprocess.check_call(
        [CA65, "--cpu", "6502", "-o", os.path.join(out, "app.o"),
         os.path.join(PANEL, "panel.s")])
    subprocess.check_call(
        [LD65, "-C", os.path.join(PANEL, "app.cfg"),
         "-o", os.path.join(out, "panel_app.bin"),
         os.path.join(out, "app.o")])
    rom = open(os.path.join(out, "panel_rom.bin"), "rb").read()
    app = open(os.path.join(out, "panel_app.bin"), "rb").read()
    if len(rom) != 0x700:
        raise SystemExit("rom is %d bytes, want 1792" % len(rom))
    return rom, app


class Bus:
    def __init__(self, rom, payload, keys):
        self.rom = rom
        self.payload = payload
        self.keys = list(keys)
        self.mem = [0] * 65536
        self.mem[0x07F8] = 0xC1
        self.phase = "sync"
        self.rx = []
        self.tx = []
        self.line = bytearray()
        self.commands = []
        self.cout = []
        self.ctrl = []
        self.getln = 0
        for i, b in enumerate(rom):
            self.mem[0xC800 + i] = b
        # KEYIN reads the next scripted key from $C0FF.
        self.plant(0xFD1B, [0xAD, 0xFF, 0xC0, 0x60])
        # COUT stores A at $C0FE.
        self.plant(0xFDED, [0x8D, 0xFE, 0xC0, 0x60])
        self.plant(0xFC58, [0x60])
        self.plant(0xFC22, [0x60])  # VTAB
        # GETLN1 should not run in the scripted path. X = 0, RTS.
        self.plant(0xFD6F, [0xA2, 0x00, 0x60])

    def plant(self, addr, blob):
        for i, b in enumerate(blob):
            self.mem[addr + i] = b

    def port(self):
        slot = self.mem[0x07F8] & 0x0F
        return 0xC080 + (slot << 4) + 8

    def reply(self, cmd):
        if cmd == b"screen":
            text = b"IW-PICO\rNET up\r.\r"
        elif cmd == b"sample":
            text = b"queued\r.\r"
        else:
            text = b"ok\r.\r"
        self.rx.extend(text)

    def on_data(self, val):
        self.tx.append(val)
        if self.phase == "sync":
            if val == 0xA5:
                n = len(self.payload)
                self.rx = [0x5A, n & 0xFF, (n >> 8) & 0xFF] + list(self.payload)
                self.phase = "line"
            return
        if val == 0x42 and not self.line:
            self.commands.append(b"\x42")
            self.rx.append(0x42)
            return
        if val == 0x0D:
            cmd = bytes(self.line)
            self.line = bytearray()
            self.commands.append(cmd)
            self.reply(cmd)
            return
        self.line.append(val)

    def __getitem__(self, addr):
        if isinstance(addr, slice):
            return [self[i] for i in range(*addr.indices(65536))]
        addr &= 0xFFFF
        base = self.port()
        if addr == base + 1:
            st = 0x10
            if self.rx:
                st |= 0x08
            return st
        if addr == base:
            if not self.rx:
                return 0
            return self.rx.pop(0)
        if addr == 0xC0FF:
            if not self.keys:
                return 0xB0
            return (self.keys.pop(0) | 0x80) & 0xFF
        return self.mem[addr]

    def __setitem__(self, addr, value):
        if isinstance(addr, slice):
            for i, v in zip(range(*addr.indices(65536)), value):
                self[i] = v
            return
        addr &= 0xFFFF
        value &= 0xFF
        base = self.port()
        if addr == base:
            self.on_data(value)
            return
        if addr == base + 3:
            self.ctrl.append(value)
            return
        if addr == 0xC0FE:
            self.cout.append(value)
            return
        if addr == 0xFD6F:
            self.getln += 1
        self.mem[addr] = value


def run(bus, pc, limit=2000000):
    cpu = MPU(memory=bus, pc=pc)
    cpu.p &= ~0x08
    for _ in range(limit):
        if cpu.pc == 0xE003:
            return cpu
        if cpu.pc == 0xFD6F:
            bus.getln += 1
        cpu.step()
    raise SystemExit("did not reach warm start from $%04X" % pc)


def check_entries(rom):
    bus = Bus(rom, b"", [])
    cpu = MPU(memory=bus)
    for off in (0x00, 0x05, 0x9B, 0xB5, 0xBF, 0xFC):
        cpu.pc = 0xC800 + off
        cpu.step()
        if cpu.pc != 0xC8FF:
            raise SystemExit("entry $%04X went to $%04X" % (0xC800 + off, cpu.pc))


def check_loader(rom):
    payload = bytearray(300)
    payload[0:3] = bytes([0x4C, 0x03, 0xE0])
    for i in range(3, 300):
        payload[i] = (i * 17) & 0xFF
    payload[10] = 0x00
    payload[200] = 0xFF
    payload[255] = 0x5A
    payload[256] = 0x80
    bus = Bus(rom, payload, [])
    saved = [0x11, 0x22, 0x33, 0x44, 0x55, 0x66]
    for i, b in enumerate(saved):
        bus.mem[0x06 + i] = b
    run(bus, 0xC800, limit=500000)
    if bus.mem[0x8F00:0x8F06] != saved:
        raise SystemExit("loader did not save zero page: %s" % bus.mem[0x8F00:0x8F06])
    got = bytes(bus.mem[0x9000:0x9000 + len(payload)])
    if got != bytes(payload):
        for i, (a, b) in enumerate(zip(got, payload)):
            if a != b:
                raise SystemExit("image mismatch at $%04X: %02X want %02X" % (0x9000 + i, a, b))
    if not bus.ctrl or bus.ctrl[0] != 0:
        raise SystemExit("control register not set to 8-bit: %s" % bus.ctrl)
    if not bus.tx or bus.tx[0] != 0xA5:
        raise SystemExit("sync byte missing: %s" % bus.tx[:8])


def check_discover_back(rom, app):
    """The wait screen names the search. The result is a menu: 0 returns
    to the printer menu, and 1-9 send that printer. No line editor."""
    bus = Bus(rom, app, [ord("2"), ord("1"), ord("0"), ord("0"), ord("0")])
    run(bus, 0xC800)
    cmds = bus.commands
    text = bytes(b & 0x7F for b in bus.cout)
    if b"ipp discover" not in cmds:
        raise SystemExit("discover was not sent: %s" % cmds)
    if any(c.startswith(b"ipp discover ") for c in cmds):
        raise SystemExit("0 was sent as a printer number: %s" % cmds)
    if b"discovery in progress" not in text:
        raise SystemExit("wait screen missing: %s" % text)
    if b"esc back" in text:
        raise SystemExit("discover offered esc back: %s" % text)
    if b"0 Back" not in text or b"choice?" not in text:
        raise SystemExit("discover result is not a menu: %s" % text)
    if cmds.count(b"screen") < 2:
        raise SystemExit("main menu was not redrawn after discover: %s" % cmds)
    if bus.getln:
        raise SystemExit("GETLN ran on the way out of discover")

    bus = Bus(rom, app, [ord("2"), ord("1"), ord("2"), ord(" "), ord("0"), ord("0")])
    run(bus, 0xC800)
    if b"ipp discover 2" not in bus.commands:
        raise SystemExit("printer number was not sent: %s" % bus.commands)
    if bus.getln:
        raise SystemExit("GETLN ran while choosing a printer")


def check_diag_keys(rom, app):
    """P prints, S sends, and B leaves. None of them call GETLN."""
    bus = Bus(rom, app, [ord("3"), ord("3"), ord("p"), ord(" "),
                         ord("b"), ord("0"), ord("0")])
    run(bus, 0xC800)
    if b"diag print" not in bus.commands:
        raise SystemExit("diag print was not sent: %s" % bus.commands)
    if b"report send" in bus.commands:
        raise SystemExit("print sent a report: %s" % bus.commands)
    if bus.getln:
        raise SystemExit("GETLN ran on the diagnostic pages")

    bus = Bus(rom, app, [ord("3"), ord("3"), ord("s"), 0x0D, ord(" "),
                         ord("b"), ord("0"), ord("0")])
    run(bus, 0xC800)
    if b"report send" not in bus.commands:
        raise SystemExit("saved-email send missing: %s" % bus.commands)
    if b"report send " in bus.commands or any(
            c.startswith(b"report send ") for c in bus.commands):
        raise SystemExit("empty email was sent as an address: %s" % bus.commands)

    bus = Bus(rom, app, [ord("3"), ord("3"), ord("s"), ord("a"), ord("@"),
                         ord("b"), ord("."), ord("c"), 0x0D, ord(" "),
                         ord("b"), ord("0"), ord("0")])
    run(bus, 0xC800)
    if b"report send a@b.c" not in bus.commands:
        raise SystemExit("typed email was not sent: %s" % bus.commands)
    if bus.getln:
        raise SystemExit("GETLN ran while sending a report")


def check_password(rom, app):
    """The password editor must keep the typed bytes. Restoring X used
    to wipe the character, so the card sent NULs."""
    bus = Bus(rom, app, [ord("1"), ord("2"), ord("a"), ord("b"), 0x0D,
                         ord(" "), ord("0"), ord("0")])
    run(bus, 0xC800)
    if b"password ab" not in bus.commands:
        raise SystemExit("password was not sent: %s" % bus.commands)


def check_panel(rom, app):
    bus = Bus(rom, app, [ord("1"), ord("0"), ord("4"), ord(" "), ord("0")])
    saved = [0x11, 0x22, 0x33, 0x44, 0x55, 0x66]
    for i, b in enumerate(saved):
        bus.mem[0x06 + i] = b
    run(bus, 0xC800)
    if bus.mem[0x06:0x0C] != saved:
        raise SystemExit("zero page not restored: %s" % bus.mem[0x06:0x0C])
    if bytes(bus.mem[0x9000:0x9000 + len(app)]) != app:
        raise SystemExit("panel image was not stored intact")
    if bus.getln:
        raise SystemExit("GETLN ran during the key script")
    text = bytes(b & 0x7F for b in bus.cout)
    for needle in (b"IW-PICO SETUP", b"network", b"1 SSID", b"0 Back",
                    b"choice?", b"queued", b"any key"):
        if needle not in text:
            raise SystemExit("screen missing %r\n%s" % (needle, text))
    cmds = bus.commands
    if cmds[:3] != [b"screen", b"screen", b"sample"] or cmds[-1] != b"\x42":
        raise SystemExit("commands: %s" % cmds)
    if bus.mem[0x36] != 0xF0 or bus.mem[0x37] != 0xFD:
        raise SystemExit("CSW left at $%02X%02X" % (bus.mem[0x37], bus.mem[0x36]))


def main():
    rom, app = assemble()
    check_entries(rom)
    check_loader(rom)
    check_panel(rom, app)
    check_discover_back(rom, app)
    check_password(rom, app)
    check_diag_keys(rom, app)
    print("panel boot ok (%d byte program)" % len(app))


if __name__ == "__main__":
    sys.exit(main() or 0)
