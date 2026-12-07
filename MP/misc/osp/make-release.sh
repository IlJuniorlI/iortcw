#!/bin/bash
# Makes wolfOSP's release zips from this checkout and an OSP release zip:
#
#   MP/misc/osp/make-release.sh OSP-RELEASE.zip [OUT-DIR]
#
# gives OUT-DIR/wolfOSP-<version>-linux-i386.zip and -win32.zip (OUT-DIR:
# MP/build/wolfosp-release by default), named and dated from
# MP/wolfosp-version.mk. Each holds the client, the dedicated server and the
# renderers (and the DLLs they need on Windows), OSP's osp/ folder from the
# OSP zip (without its ospstats/: the server has the uploader built in),
# wolfOSP's server config, start script, README and licence. No RtCW data.
#
# It builds Linux i386 (make) and win32 (cross-make-mingw.sh, so MinGW's
# i686-w64-mingw32 tools must be on the PATH) in OUT-DIR, from scratch and
# without the git suffix on the version, and refuses to:
#   - build a checkout with changes to its files (commit them first);
#   - package an OSP zip whose client modules (cgame, ui) aren't signed with
#     a key this engine has built in (wolfosp-sign.py signs them), or that
#     lacks a platform's client or server modules.
# The version's files (wolfOSP's, not OSP's) carry the release date.
set -e
umask 022

die() { echo "make-release: $*" >&2; exit 1; }

[ $# -ge 1 ] && [ $# -le 2 ] || die "usage: make-release.sh OSP-RELEASE.zip [OUT-DIR]"
OSPZIP=$(readlink -f "$1") || die "$1: not found"
[ -f "$OSPZIP" ] || die "$1: not found"
MP=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$(mkdir -p "${2:-$MP/build/wolfosp-release}" && cd "${2:-$MP/build/wolfosp-release}" && pwd)
case "$OUT" in *' '*) die "$OUT: the build can't use a path with spaces" ;; esac
for t in make python3 zip unzip git; do
	command -v $t > /dev/null || die "$t is needed"
done

VERSION=$(sed -n 's/^WOLFOSP_VERSION *= *//p' "$MP/wolfosp-version.mk")
DATE=$(sed -n 's/^WOLFOSP_DATE *= *//p' "$MP/wolfosp-version.mk")
[ -n "$VERSION" ] && [ -n "$DATE" ] || die "no WOLFOSP_VERSION or WOLFOSP_DATE in wolfosp-version.mk"
date -d "$DATE" > /dev/null 2>&1 || die "WOLFOSP_DATE $DATE is not a date"

cd "$MP"
git update-index -q --refresh
git diff --quiet HEAD -- || die "the checkout has changes: commit them first (git status)"
echo "wolfOSP $VERSION ($DATE), from $(git log -1 --format='%h %s')"

WORK=$OUT/work
rm -rf "$WORK"
mkdir -p "$WORK"

# --- OSP's files, and the signatures of its client modules
unzip -q "$OSPZIP" -d "$WORK/osp-zip"
[ -d "$WORK/osp-zip/osp" ] || die "$1 has no osp/ folder at its top"
rm -rf "$WORK/osp-zip/ospstats"
for f in "$WORK/osp-zip"/*; do
	[ "$(basename "$f")" = osp ] || die "$1 holds $(basename "$f") next to osp/: not packaged without a look"
done
python3 - "$MP" "$WORK/osp-zip/osp" <<'EOF' || die "OSP's client modules are not all signed for this engine"
import os, re, subprocess, sys, zipfile
mp, osp = sys.argv[1], sys.argv[2]
src = open(os.path.join(mp, 'code', 'qcommon', 'files.c')).read()
m = re.search(r'wolfosp_module_keys\[\]\[32\]\s*=\s*\{(.*?)\n\};', src, re.S)
keys = [''.join(re.findall(r'0x([0-9a-fA-F]{2})', k)) for k in re.findall(r'\{([^{}]*)\}', m.group(1))] if m else []
if not keys or any(len(k) != 64 for k in keys):
    sys.exit('no public key found in files.c (wolfosp_module_keys)')
need = {'cgame.mp.i386.so', 'ui.mp.i386.so', 'cgame_mp_x86.dll', 'ui_mp_x86.dll'}
signed, bad = set(), []
for name in sorted(os.listdir(osp)):
    if not name.lower().endswith('.pk3'):
        continue
    path = os.path.join(osp, name)
    with zipfile.ZipFile(path) as z:
        mods = [n for n in z.namelist() if '/' not in n and n.lower().endswith(('.so', '.dll'))]
    if not mods:
        continue
    ok = any(subprocess.run([sys.executable, os.path.join(mp, 'misc', 'osp', 'wolfosp-sign.py'), 'verify', k, path],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0 for k in keys)
    print('  osp/%s: %s (%s)' % (name, 'signed' if ok else 'NOT SIGNED', ', '.join(mods)))
    if ok:
        signed.update(m.lower() for m in mods)
    else:
        bad.append(name)
if bad:
    sys.exit('not signed with this engine\'s key: %s (sign it with wolfosp-sign.py, or remove it)' % ', '.join(bad))
if need - signed:
    sys.exit('no signed pk3 holds %s' % ', '.join(sorted(need - signed)))
EOF
for f in qagame.mp.i386.so qagame_mp_x86.dll; do
	[ -f "$WORK/osp-zip/osp/$f" ] || die "$1 has no osp/$f"
done
[ -f "$WORK/osp-zip/osp/stopwatch-pub-server.cfg" ] || \
	echo "make-release: warning: $1 has no osp/stopwatch-pub-server.cfg, which wolfosp-server.cfg runs" >&2

# --- the builds: from scratch, without the git suffix
echo "building Linux i386 (log: $WORK/linux.log)"
make release GIT_REV= BUILD_DIR="$WORK/build" > "$WORK/linux.log" 2>&1 || die "the Linux build failed: $WORK/linux.log"
echo "building win32 (log: $WORK/win32.log)"
# without the host compiler's search paths, set for a 32-bit Linux build:
# MinGW's compilers would read the Linux headers and libraries
env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH -u LIBRARY_PATH \
	./cross-make-mingw.sh release GIT_REV= BUILD_DIR="$WORK/build" > "$WORK/win32.log" 2>&1 || die "the win32 build failed: $WORK/win32.log"
LIN=$WORK/build/release-linux-x86
WIN=$WORK/build/release-mingw32-x86

# --- a package: stage DIR, then the zip
crlf() { sed -i 's/\r*$/\r/' "$@"; }
stage() {	# stage <dir> <eol: lf|crlf> <osp server module to leave out> <files...>
	local dir=$1 eol=$2 other=$3 f
	shift 3
	mkdir -p "$dir"
	cp -a "$WORK/osp-zip/osp" "$dir/osp"
	rm -f "$dir/osp/$other"
	for f in "$@"; do
		cp "$f" "$dir/"
	done
	cp misc/osp/wolfosp-server.cfg "$dir/osp/"
	cp COPYING.txt "$dir/"
	sed -e "s/@WOLFOSP_VERSION@/$VERSION/g" -e "s/@WOLFOSP_DATE@/$DATE/g" misc/osp/README-wolfOSP.txt > "$dir/README-wolfOSP.txt"
	if [ "$eol" = crlf ]; then
		crlf "$dir/README-wolfOSP.txt" "$dir/COPYING.txt" "$dir/osp/wolfosp-server.cfg"
	fi
	# wolfOSP's files carry the release date; OSP's keep theirs
	# (and osp/, whose contents this changed), so every build gives the same zip
	for f in "$dir"/* "$dir/osp/wolfosp-server.cfg"; do
		[ -d "$f" ] || touch -d "$DATE 12:00" "$f"
	done
	touch -d "$DATE 12:00" "$dir/osp"
	# no write access but the owner's (unzip applies these modes as they are)
	find "$dir" -type d -exec chmod 755 {} +
	find "$dir" -type f -exec chmod 644 {} +
}
pack() {	# pack <dir> <zip>
	rm -f "$2"
	( cd "$1" && find . -mindepth 1 | sed 's|^\./||' | LC_ALL=C sort | zip -q -X -@ "$2" )
	echo "  $2"
}

L=$WORK/linux
stage "$L" lf qagame_mp_x86.dll \
	"$LIN/wolfOSP.x86" "$LIN/wolfOSPded.x86" "$LIN/renderer_mp_opengl1_i386.so" "$LIN/renderer_mp_rend2_i386.so" \
	misc/osp/wolfosp-server.sh
chmod 755 "$L/wolfOSP.x86" "$L/wolfOSPded.x86" "$L/wolfosp-server.sh"

W=$WORK/win32
stage "$W" crlf qagame.mp.i386.so \
	"$WIN/wolfOSP.x86.exe" "$WIN/wolfOSPded.x86.exe" "$WIN/renderer_mp_opengl1_x86.dll" "$WIN/renderer_mp_rend2_x86.dll" \
	"$WIN/SDL2.dll" "$WIN/OpenAL32.dll" misc/osp/wolfosp-server.bat

echo "packages:"
pack "$L" "$OUT/wolfOSP-$VERSION-linux-i386.zip"
pack "$W" "$OUT/wolfOSP-$VERSION-win32.zip"
touch -d "$DATE 12:00" "$OUT/wolfOSP-$VERSION-linux-i386.zip" "$OUT/wolfOSP-$VERSION-win32.zip"
