#!/usr/bin/env python3
"""Shared transport for the XDJ-1000MK2 1.45 diagnostic shell (232C commands).

All addresses passed to read()/write_long() should be P2 uncached aliases
(0xA0000000 | addr). The parser itself reads its command table through the
uncached alias, and using P2 throughout keeps D-cache visibility and I-cache
staleness out of the picture. See research/loader-findings.txt step 4.
"""
import os, re, select, struct, time
from xdj_probe import discover, reports

P2 = 0xA0000000
# Standalone two-digit hex tokens only: address columns and ASCII renderings
# in a reply must not be mistaken for data.
HEX_TOKEN = re.compile(r'(?<![0-9A-Za-z])[0-9a-fA-F]{2}(?![0-9A-Za-z])')


def uncached(address):
    """P2 (non-cacheable, unmapped) alias of a physical/P0 address."""
    return P2 | (address & 0x1FFFFFFF)


class Shell:
    def __init__(self, device=None, timeout=2.0, verbose=True):
        if device is None:
            found = discover()
            if len(found) != 1:
                raise RuntimeError(f'expected exactly one MK2, found {found}')
            device = found[0]
        self.device = device
        self.timeout = timeout
        self.verbose = verbose
        self.fd = os.open(device, os.O_RDWR | os.O_NONBLOCK)

    def close(self):
        os.close(self.fd)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def exchange(self, command):
        """Send one command; return the reply, stopping as soon as it ends.

        The early return on CRLF is what makes an upload loop usable: waiting
        out a fixed timeout per command costs seconds per byte of payload.
        """
        for report in reports(command):
            if os.write(self.fd, report) != len(report):
                raise OSError('short HID write')
        end = time.monotonic() + self.timeout
        out = b''
        while time.monotonic() < end:
            if select.select([self.fd], [], [], max(0, end - time.monotonic()))[0]:
                data = os.read(self.fd, 64)
                if not data:
                    raise OSError('device disconnected')
                out += data.rstrip(b'\0')
                if out.endswith(b'\r\n'):
                    break
        if self.verbose:
            print(f'  {command:<28} -> {out!r}', flush=True)
        return out

    def handshake(self, expect_version=b'1.45'):
        self.exchange('$CDJ')
        version = self.exchange('?V').strip()
        if expect_version is not None and version != expect_version:
            raise RuntimeError(f'firmware is {version!r}, this tool requires {expect_version!r}')
        return version

    def read(self, address, length, chunk=16):
        """Read length bytes. 16-byte BR replies are proven on hardware."""
        out = b''
        while len(out) < length:
            n = min(chunk, length - len(out))
            at = address + len(out)
            reply = self.exchange(f'{at:x},{n - 1:x}BR').decode('ascii', errors='replace')
            data = bytes(int(v, 16) for v in HEX_TOKEN.findall(reply))
            if len(data) != n:
                raise RuntimeError(f'{at:#x}: ambiguous memory reply, parsed {len(data)} of {n} bytes')
            out += data
        return out

    def read_long(self, address):
        return struct.unpack('<I', self.read(address, 4))[0]

    def write_long(self, address, value):
        """LW stores a 32-bit value; the handler rounds the address down to 4."""
        if address % 4:
            raise ValueError(f'{address:#x} is not 4-byte aligned; LW would round it down')
        self.exchange(f'{address:x},{value & 0xFFFFFFFF:x}LW')

    def blast_write(self, address, data, chunk=64, settle=0.3):
        """Upload many 32-bit words fast: send LW reports without waiting for
        each reply, draining IN every `chunk` writes so replies cannot back up.
        ~870 words/s. Integrity is the caller's job (checksum or readback)."""
        import select
        if address % 4 or len(data) % 4:
            raise ValueError('blast_write needs 4-byte alignment')
        def drain():
            while select.select([self.fd], [], [], 0)[0]:
                if not os.read(self.fd, 64):
                    break
        drain()
        for i in range(len(data) // 4):
            val = struct.unpack_from('<I', data, i * 4)[0]
            raw = f'{address + i*4:x},{val:x}LW'.encode('ascii') + b'\r\0'
            rep = b'\0' + raw[:64].ljust(64, b'\0')
            if os.write(self.fd, rep) != len(rep):
                raise OSError('short HID write')
            if (i + 1) % chunk == 0:
                drain()
        end = time.monotonic() + settle
        while time.monotonic() < end:
            drain()

    def write_bytes(self, address, data):
        if address % 4 or len(data) % 4:
            raise ValueError('block writes must be 4-byte aligned in address and length')
        for offset in range(0, len(data), 4):
            self.write_long(address + offset, struct.unpack_from('<I', data, offset)[0])
