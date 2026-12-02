#!/usr/bin/env python3
"""MK2 1.45 RAM dispatch test: temporarily route GD to ?V, then restore.
Writes one command-table pointer through the uncached alias. No flash writes.
"""
import argparse, os, re, select, struct, time
from xdj_probe import discover, reports

SLOT=0xa8088be4
ORIGINAL=0x09249376
VERSION=0x09248212

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--run',action='store_true',help='perform the temporary RAM hook test')
    a=ap.parse_args()
    if not a.run:
        ap.exit(0,'Prepared: GD -> existing ?V handler -> restore GD. Pass --run to execute.\n')
    devices=discover()
    if len(devices)!=1: ap.error(f'expected exactly one MK2, found {devices}')
    fd=os.open(devices[0],os.O_RDWR|os.O_NONBLOCK)
    def exchange(cmd):
        for report in reports(cmd):
            if os.write(fd,report)!=len(report): raise OSError('short HID write')
        end=time.monotonic()+2;out=b''
        while time.monotonic()<end:
            if select.select([fd],[],[],max(0,end-time.monotonic()))[0]:
                data=os.read(fd,64)
                if not data: raise OSError('disconnected')
                out+=data.rstrip(b'\0')
        print(cmd,repr(out),flush=True)
        return out
    def read(address,n):
        reply=exchange(f'{address:x},{n-1:x}BR').decode('ascii')
        tokens=re.findall(r'(?<![0-9A-Za-z])[0-9a-fA-F]{2}(?![0-9A-Za-z])',reply)
        data=bytes(int(x,16) for x in tokens)
        if len(data)!=n: raise RuntimeError('ambiguous memory reply')
        return data
    def word(value):return struct.pack('<I',value)
    armed=False
    try:
        exchange('$CDJ')
        if exchange('?V').strip()!=b'1.45':raise RuntimeError('requires firmware 1.45')
        if read(SLOT,4)!=word(ORIGINAL):raise RuntimeError('GD pointer is not stock')
        if read(0xa8088b98,8)!=bytes.fromhex('563f000012822409'):
            raise RuntimeError('version handler table entry differs')
        if read(ORIGINAL,4)!=bytes.fromhex('0b000900'):raise RuntimeError('GD handler differs')
        # Mark before sending: even a failed/short transaction might write.
        armed=True
        exchange(f'{SLOT:x},{VERSION:x}LW')
        if read(SLOT,4)!=word(VERSION):raise RuntimeError('hook readback failed')
        if exchange('GD').strip()!=b'1.45':raise RuntimeError('GD did not execute version handler')
        print('Execution redirect succeeded.',flush=True)
    finally:
        try:
            if armed:
                exchange(f'{SLOT:x},{ORIGINAL:x}LW')
                if read(SLOT,4)!=word(ORIGINAL):
                    raise RuntimeError('RESTORE FAILED: power-cycle the deck before further use')
                print('Original GD pointer restored and verified.',flush=True)
        finally:os.close(fd)
if __name__=='__main__':main()
