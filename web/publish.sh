#!/bin/sh
# Build the deployable deck images and their payloads, and put them in
# web/installer/fw/ with a manifest, for the WebHID installer on GitHub
# Pages (.github/workflows/pages.yml deploys web/ on a push to main).
#
# The XDJ-1000MK2 goes in fw/ (the default the page loads); each other deck in
# fw/<board>/.  The takeover payload is board-agnostic, so every deck gets
# the same copy; the fast loader is not (its scratch-gap addresses and USB
# controller differ), so each deck gets its own build as fw/.../fastload.bin.
# The XDJ-700 also gets the payloads of the page's read-only diagnostics
# (dspregs.bin for ?dsp, peek.bin for ?panel), linked at its scratch gap.
#
#   web/publish.sh          # build, copy, commit; then git push
# PUBLISH_TRAILER, if set, is added to the commit message (attribution lines).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
if [ -n "$(git status --porcelain -- cdj2000 p4 src host)" ]; then
    echo "uncommitted changes under cdj2000/ p4/ src/ host/: publish a committed build" >&2; exit 1
fi
make -s -C host/payloads fastload.bin fastload_xdj700.bin takeover.bin dspregs_xdj700.bin peek_xdj700.bin

# emit <board> <fw-dir> <stock-version> <fast-loader>: build SQ=1 and write the dir + manifest.
emit() {
    board=$1; fw=web/installer/$2; stock=$3; loader=$4
    make -s -C cdj2000 BOARD=$board SQ=1
    mkdir -p "$fw"
    cp cdj2000/build-$board/main.bin host/payloads/takeover.bin "$fw/"
    cp host/payloads/$loader "$fw/fastload.bin"
    python3 - "$fw" "$board" "$stock" "$(git rev-parse HEAD)" <<'PY'
import json, sys, time
sys.path.insert(0, 'host')
import xdj_bigscreen as b
fw, board, stock, commit = sys.argv[1:5]
img = b.padded(open(f'{fw}/main.bin', 'rb').read())
json.dump({'commit': commit, 'built': time.strftime('%Y-%m-%d'), 'board': board, 'stock': stock,
           'image_bytes': len(img), 'image_hash': b.host_sum(img)}, open(f'{fw}/manifest.json', 'w'), indent=1)
print(f'{board}: image {len(img)} bytes, hash {b.host_sum(img):08x}, from {commit[:7]}')
PY
}

emit xdj1000mk2 fw        1.45 fastload.bin
emit xdj700     fw/xdj700 1.15 fastload_xdj700.bin
# The XDJ-700's read-only diagnostics (?dsp, ?panel): built for its scratch gap.
cp host/payloads/dspregs_xdj700.bin web/installer/fw/xdj700/dspregs.bin
cp host/payloads/peek_xdj700.bin web/installer/fw/xdj700/peek.bin

git add web/installer/fw
git commit -q -m "web installer: firmware from $(git rev-parse --short HEAD)" ${PUBLISH_TRAILER:+-m "$PUBLISH_TRAILER"} -- web/installer/fw
echo "committed; git push to deploy"
