#!/usr/bin/env python3
"""Verify the local MK2 v1.45 MAIN image and extract its shell dispatch table."""
import argparse, hashlib, json, struct
from pathlib import Path
EXPECTED='16928d8c34df9b22e51eb284eb003303690546f37ea3615e6b601b1e96b77571'
ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('main');a=ap.parse_args()
d=Path(a.main).read_bytes()
if hashlib.sha256(d).hexdigest()!=EXPECTED: ap.error('MAIN hash differs; refusing version-specific analysis')
entries=[]
for offset in range(0x88af0,0x88c20,8):
    code,argc,radix,handler=struct.unpack_from('<HBBI',d,offset)
    entries.append(dict(command=code.to_bytes(2,'big').decode(),argc=argc,radix=radix,
                        pointer_address=hex(0x08000000+offset+4),handler=hex(handler)))
assert d[0x1249376:0x124937a]==bytes.fromhex('0b000900') # rts; nop
assert d[0x1249a36:0x1249a3c]==bytes.fromhex('a1520b420900') # load pointer; jsr; nop
print(json.dumps({'main_sha256':EXPECTED,'status':'static analysis; no live-device validation',
 'gd_handler_bytes':d[0x1249376:0x124937a].hex(),'dispatch_bytes':d[0x1249a36:0x1249a3c].hex(),
 'commands':entries},indent=2))
