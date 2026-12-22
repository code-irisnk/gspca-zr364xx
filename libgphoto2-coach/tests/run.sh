#!/usr/bin/env bash
# Runs the real gphoto2 program with coach.so against the fake camera.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export CAMLIBS="$root/build/camlibs" IOLIBS="$root/build/iolibs"
export COACH_CARD="$tmp/card" HOME="$tmp" LC_ALL=C
export XDG_CONFIG_HOME="$tmp"
mkdir "$tmp/card"
python3 "$root/tests/make_photos.py" "$tmp/card"

fail() { echo "FAIL: $1" >&2; cat "$tmp/log" >&2; exit 1; }
# run NAME ARGS...: runs gphoto2 in a new directory $tmp/NAME
run() {
	dir="$tmp/$1"; mkdir "$dir"; shift
	(cd "$dir" && timeout 60 gphoto2 --port usb:001,001 --camera "Trust PowerC@m 910Z" "$@") \
		>"$tmp/log" 2>&1
}
shots() { grep -c 'FAKE > 1f 50' "$tmp/log" || true; }

gphoto2 --auto-detect >"$tmp/log" 2>&1
grep -q '^Trust PowerC@m 910Z ' "$tmp/log" || fail "auto-detect"
echo "ok auto-detect"

run list --list-files || fail "list"
grep -q '#3 *01010003.JPG' "$tmp/log" || fail "list content"
# photo 3 is larger than a chunk: reading its date must not download all of it
[ "$(grep -c 'FAKE > 02' "$tmp/log")" = 3 ] || fail "list downloads whole photos"
echo "ok list"

run summary --summary || fail "summary"
grep -q 'Photos on the card: 3' "$tmp/log" || fail "summary content"
echo "ok summary"

run all --get-all-files || fail "download"
diff -r "$tmp/card" "$tmp/all" || fail "downloaded photos differ"
echo "ok download"

run thumb --get-thumbnail 2 || fail "thumbnail"
python3 - "$tmp/thumb" <<'PY' || fail "thumbnail content"
import os, sys
f, = os.listdir(sys.argv[1])
assert open(os.path.join(sys.argv[1], f), "rb").read() == b"\xff\xd8" + b"thumbnail" * 20 + b"\xff\xd9"
PY
run mixed --get-all-thumbnails --get-all-files || fail "download after thumbnails"
for f in "$tmp"/card/*; do cmp "$f" "$tmp/mixed/${f##*/}" || fail "download after thumbnails differs"; done
echo "ok thumbnail"

run capture --capture-image-and-download --keep --filename shot.jpg || fail "capture"
cmp "$tmp/card/01010001.JPG" "$tmp/capture/shot.jpg" || fail "captured photo differs"
[ "$(shots)" = 1 ] || fail "expected one shot"
grep -q 'trying to delete' "$tmp/log" && fail "gphoto2 tried to delete the photo"
echo "ok capture"

COACH_NAMES=SAME.JPG,SAME.JPG,A/B.JPG run names --get-all-files || fail "repeated names"
cmp "$tmp/card/01010001.JPG" "$tmp/names/SAME.JPG" || fail "first repeated name"
cmp "$tmp/card/01010002.JPG" "$tmp/names/00002_SAME.JPG" || fail "second repeated name"
cmp "$tmp/card/01010003.JPG" "$tmp/names/A_B.JPG" || fail "slash in a name"
echo "ok repeated names"

for f in short garbage; do
	if COACH_FAULT=$f run "$f" --get-file 3; then fail "$f download did not fail"; fi
	[ -z "$(ls "$tmp/$f")" ] || fail "$f download left a file"
done
grep -q 'FAKE > ba' "$tmp/log" && fail "delete was sent"
echo "ok damaged downloads"

# gphoto2 exits with 0 after most capture errors, so check the message
COACH_FAULT=full run full --capture-image || true
grep -q 'memory card is full' "$tmp/log" || fail "full card not reported"
[ "$(shots)" = 0 ] || fail "full card: a photo was taken"
COACH_FAULT=badcard run badcard --capture-image || true
grep -q 'no usable memory card' "$tmp/log" || fail "missing card not reported"
[ "$(shots)" = 0 ] || fail "missing card: a photo was taken"
if COACH_FAULT=badcard run badlist --list-files; then fail "list without a card did not fail"; fi
echo "ok full and missing card"
