#!/usr/bin/env python3
"""Linux XDJ-1000MK2 diagnostic handshake/version probe. No memory writes."""
import argparse, json, os, select, time, re
from pathlib import Path

def reports(command):
    raw = command.encode('ascii') + b'\r\0'
    return [b'\0' + raw[i:i+64].ljust(64, b'\0') for i in range(0,len(raw),64)]

def discover():
    found=[]
    for p in Path('/sys/class/hidraw').glob('hidraw*'):
        try:
            info=(p/'device/uevent').read_text()
            if 'HID_ID=0003:00002B73:00000011' in info:
                found.append('/dev/'+p.name)
        except OSError: pass
    return found

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--device'); ap.add_argument('--log',default='xdj-probe.jsonl')
    ap.add_argument('--list',action='store_true')
    ap.add_argument('--verify-145',action='store_true',help='read and compare known v1.45 RAM bytes; no memory writes')
    a=ap.parse_args(); devices=discover()
    if a.list:
        print(json.dumps([{'path':p,'accessible':os.access(p,os.R_OK|os.W_OK)} for p in devices],indent=2));return
    if a.device and a.device not in devices: ap.error('device is not the enumerated XDJ-1000MK2')
    if not a.device and len(devices)!=1: ap.error(f'expected one MK2, found {devices}')
    path=a.device or devices[0]
    try: fd=os.open(path,os.O_RDWR|os.O_NONBLOCK)
    except OSError as e: ap.exit(1,f'Cannot open {path}: {e}\nRun this probe on the host with access to that device.\n')
    try:
        with open(a.log,'x') as log:
            def record(direction,b):
                log.write(json.dumps({'time':time.time(),'direction':direction,'hex':b.hex()})+'\n');log.flush()
            def collect(seconds):
                end=time.monotonic()+seconds; out=b''
                while time.monotonic()<end:
                    if select.select([fd],[],[],max(0,end-time.monotonic()))[0]:
                        b=os.read(fd,64)
                        if not b: raise OSError('device disconnected')
                        record('in',b);out+=b.rstrip(b'\0')
                return out
            collect(.2)
            for cmd in ['$CDJ','?V']:
                for report in reports(cmd):
                    if os.write(fd,report)!=len(report): raise OSError('short HID write')
                    record('out-api',report)
                reply=collect(2)
                print(cmd,repr(reply))
                if cmd=='?V' and not reply: raise OSError('no version response; shell not verified')
            if a.verify_145:
                if reply.strip()!=b'1.45':
                    raise OSError('version is not exactly 1.45; no memory reads attempted')
                checks = {
                    0x08088be0: bytes.fromhex('4447000076932409'),
                    0x09249376: bytes.fromhex('0b000900'),
                    0x09249a36: bytes.fromhex('a1520b420900'),
                    0x080897a4: b'Communication er',
                }
                for address, expected in checks.items():
                    cmd=f'{address:x},{len(expected)-1:x}BR'
                    for report in reports(cmd):
                        if os.write(fd,report)!=len(report): raise OSError('short HID write')
                        record('out-api',report)
                    raw=collect(3)
                    print(cmd,repr(raw))
                    # Only standalone two-digit hex tokens; address columns
                    # and ASCII renderings are not interpreted as data.
                    text=raw.decode('ascii',errors='replace')
                    tokens=re.findall(r'(?<![0-9A-Za-z])[0-9a-fA-F]{2}(?![0-9A-Za-z])',text)
                    actual=bytes(int(v,16) for v in tokens)
                    if actual!=expected:
                        raise OSError(f'{address:#x}: reply is ambiguous or bytes differ; inspect log. Expected {expected.hex()}, parsed {actual.hex()}')
                print('PASS: v1.45 shell table, empty GD handler, dispatch and reference string match. No memory writes performed.')
    finally: os.close(fd)
if __name__=='__main__': main()
