#!/bin/sh
# Build the deployable XDJ-1000MK2 image and its payloads, and put them in
# web/installer/fw/ with a manifest, for the WebHID installer on GitHub
# Pages (.github/workflows/pages.yml deploys web/ on a push to main).
#
#   web/publish.sh          # build, copy, commit; then git push
# PUBLISH_TRAILER, if set, is added to the commit message (attribution lines).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
if [ -n "$(git status --porcelain -- cdj2000 p4 src host)" ]; then
    echo "uncommitted changes under cdj2000/ p4/ src/ host/: publish a committed build" >&2; exit 1
fi
make -s -C cdj2000 BOARD=xdj1000mk2 SQ=1
make -s -C host/payloads fastload.bin takeover.bin
FW=web/installer/fw
mkdir -p $FW
cp cdj2000/build-xdj1000mk2/main.bin host/payloads/fastload.bin host/payloads/takeover.bin $FW/
python3 - "$FW" "$(git rev-parse HEAD)" <<'PY'
import json, sys, time
sys.path.insert(0, 'host')
import xdj_bigscreen as b
fw, commit = sys.argv[1], sys.argv[2]
img = b.padded(open(f'{fw}/main.bin', 'rb').read())
json.dump({'commit': commit, 'built': time.strftime('%Y-%m-%d'), 'board': 'xdj1000mk2', 'stock': '1.45',
           'image_bytes': len(img), 'image_hash': b.host_sum(img)}, open(f'{fw}/manifest.json', 'w'), indent=1)
print(f'image {len(img)} bytes, hash {b.host_sum(img):08x}, from {commit[:7]}')
PY
git add $FW
git commit -q -m "web installer: firmware from $(git rev-parse --short HEAD)" ${PUBLISH_TRAILER:+-m "$PUBLISH_TRAILER"} -- $FW
echo "committed; git push to deploy"
