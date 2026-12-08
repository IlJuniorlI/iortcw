#!/bin/bash
# Makes iortcwOSP's release zips from this checkout and an OSP release zip:
#
#   MP/misc/osp/make-release.sh OSP-RELEASE.zip [OUT-DIR]
#
# gives OUT-DIR/iortcwOSP-<version>-linux-i386.zip and -win32.zip (OUT-DIR:
# MP/build/iortcwosp-release by default), named and dated from
# MP/iortcwosp-version.mk. Each holds the client, the dedicated server and the
# renderers (and the DLLs they need on Windows), OSP's osp/ folder from the
# OSP zip (without its ospstats/: the server has the uploader built in),
# iortcwOSP's server config, start script, README and licence. No RtCW data:
# an empty main/ for RtCW's pak files.
#
# It builds Linux i386 (make) and win32 (cross-make-mingw.sh, so MinGW's
# i686-w64-mingw32 tools must be on the PATH) in OUT-DIR/iortcwosp-release-work
# (emptied each run; a failed run leaves its logs there), from scratch and
# without the git suffix on the version, with the Makefile's own settings
# (none from the environment, and no Makefile.local), ships iortcwOSP's
# binaries stripped (as "make copyfiles" installs them), and refuses to:
#   - build a checkout with changes to its files (commit them first), or
#     with a Makefile.local;
#   - package an OSP zip whose client modules (cgame, ui) aren't signed with
#     a key this engine has built in (iortcwosp-sign.py signs them), or that
#     lacks a platform's client or server modules.
# The version's files (iortcwOSP's, not OSP's) carry the release date.
set -e
umask 022
# unzip and zip turn file times to and from local time: in one zone, every
# machine makes the same zip of the same files
export TZ=UTC

die() { echo "make-release: $*" >&2; exit 1; }

[ $# -ge 1 ] && [ $# -le 2 ] || die "usage: make-release.sh OSP-RELEASE.zip [OUT-DIR]"
OSPZIP=$(readlink -f "$1") || die "$1: not found"
[ -f "$OSPZIP" ] || die "$1: not found"
MP=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$(mkdir -p "${2:-$MP/build/iortcwosp-release}" && cd "${2:-$MP/build/iortcwosp-release}" && pwd)
# make takes file names apart at spaces and reads $ # : % = and quotes
for p in "$MP" "$OUT"; do
	case "$p" in *[!A-Za-z0-9._/+-]*) die "$p: the build needs a path of letters, digits and . _ / + - only" ;; esac
done
for t in make python3 zip unzip git strip; do
	command -v $t > /dev/null || die "$t is needed"
done
command -v i686-w64-mingw32-strip > /dev/null || die "MinGW's i686-w64-mingw32 tools are needed on the PATH"

VERSION=$(sed -n 's/^IORTCWOSP_VERSION *= *//p' "$MP/iortcwosp-version.mk")
DATE=$(sed -n 's/^IORTCWOSP_DATE *= *//p' "$MP/iortcwosp-version.mk")
[ -n "$VERSION" ] && [ -n "$DATE" ] || die "no IORTCWOSP_VERSION or IORTCWOSP_DATE in iortcwosp-version.mk"
# (both go into file names and, quoted by the Makefile, the compiler's command line)
[[ $VERSION =~ ^[A-Za-z0-9.+-]+$ ]] || die "IORTCWOSP_VERSION $VERSION: letters, digits and . + - only"
[[ $DATE =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]] && date -d "$DATE" > /dev/null 2>&1 || \
	die "IORTCWOSP_DATE $DATE is not a date (YYYY-MM-DD)"

cd "$MP"
git update-index -q --refresh
git diff --quiet HEAD -- || die "the checkout has changes: commit them first (git status)"
[ ! -e Makefile.local ] || die "$MP/Makefile.local changes what the Makefile builds: move it away for a release"
echo "iortcwOSP $VERSION ($DATE), from $(git log -1 --format='%h %s')"

# the work folder: only one this script made (its marker file there) is
# emptied, never a folder of the user's that has the name. The marker stays
# (an emptying cut short leaves the folder still the script's), and the
# folder is made writable first (a run cut short just after the unzip
# below may have left a read-only folder of the OSP zip's).
WORK=$OUT/iortcwosp-release-work
if [ -e "$WORK" ]; then
	[ -f "$WORK/.make-release" ] || die "$WORK was not made by make-release.sh: move it away"
	chmod -R u+rwx "$WORK"
	find "$WORK" -mindepth 1 -maxdepth 1 ! -name .make-release -exec rm -rf {} +
else
	mkdir "$WORK"
	touch "$WORK/.make-release"
fi
# no zips of an earlier run under this run's names if this one fails
rm -f "$OUT/iortcwOSP-$VERSION-linux-i386.zip" "$OUT/iortcwOSP-$VERSION-win32.zip"

# --- OSP's files, and the signatures of its client modules
unzip -q "$OSPZIP" -d "$WORK/osp-zip"
# unzip gives files and folders the zip's modes, which may be read-only or
# unreadable: the script reads them, removes ospstats/ and takes files out
# of osp/ (the packages get modes of their own)
chmod -R u+rwX "$WORK/osp-zip"
[ -d "$WORK/osp-zip/osp" ] || die "$1 has no osp/ folder at its top"
rm -rf "$WORK/osp-zip/ospstats"
# unzip makes a zip's symbolic links links, which cp -a keeps and zip follows:
# the release would carry whatever file on this machine one names
links=$(cd "$WORK/osp-zip" && find . -type l | sed 's|^\./||' | LC_ALL=C sort)
[ -z "$links" ] || die "$1 holds $(printf '%s\n' "$links" | wc -l) symbolic link(s), not packaged: $(printf '%s\n' "$links" | head -5 | tr '\n' ' ')"
for f in "$WORK/osp-zip"/*; do
	[ "$(basename "$f")" = osp ] || die "$1 holds $(basename "$f") next to osp/: not packaged without a look"
done
python3 - "$MP" "$WORK/osp-zip/osp" <<'EOF' || die "OSP's client modules are not all signed for this engine"
import os, re, subprocess, sys, zipfile
mp, osp = sys.argv[1], sys.argv[2]
src = open(os.path.join(mp, 'code', 'qcommon', 'files.c')).read()
m = re.search(r'iortcwosp_module_keys\[\]\[32\]\s*=\s*\{(.*?)\n\};', src, re.S)
keys = [''.join(re.findall(r'0x([0-9a-fA-F]{2})', k)) for k in re.findall(r'\{([^{}]*)\}', m.group(1))] if m else []
if not keys or any(len(k) != 64 for k in keys):
    sys.exit('no public key found in files.c (iortcwosp_module_keys)')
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
    ok = any(subprocess.run([sys.executable, os.path.join(mp, 'misc', 'osp', 'iortcwosp-sign.py'), 'verify', k, path],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0 for k in keys)
    print('  osp/%s: %s (%s)' % (name, 'signed' if ok else 'NOT SIGNED', ', '.join(mods)))
    if ok:
        signed.update(m.lower() for m in mods)
    else:
        bad.append(name)
if bad:
    sys.exit('not signed with this engine\'s key: %s (sign it with iortcwosp-sign.py, or remove it)' % ', '.join(bad))
if need - signed:
    sys.exit('no signed pk3 holds %s' % ', '.join(sorted(need - signed)))
EOF
for f in qagame.mp.i386.so qagame_mp_x86.dll; do
	[ -f "$WORK/osp-zip/osp/$f" ] || die "$1 has no osp/$f"
done
[ -f "$WORK/osp-zip/osp/stopwatch-pub-server.cfg" ] || \
	echo "make-release: warning: $1 has no osp/stopwatch-pub-server.cfg, which iortcwosp-server.cfg runs" >&2

# --- the builds: from scratch, without the git suffix
# The Makefile takes any variable from the environment (CFLAGS, CC, ARCH,
# PLATFORM, VERSION, USE_*, BUILD_* and the rest): the builds get none of it,
# only the PATH, make's -j, and for the Linux build the compiler's search
# paths (a 32-bit build may need them; MinGW's compilers would read the
# Linux headers and libraries through them)
# make's -j from MAKEFLAGS, as make reads it: -jN, -j N, --jobs=N, --jobs N,
# in -kjN, or in a first word without its dash (kj8); the last one counts.
# A -j with no number, no limit, gets one job per core instead.
jobs=
flags=" $MAKEFLAGS "
if [[ $flags =~ ^\ *([A-Za-z][A-Za-z0-9]*)\ (.*)$ ]]; then
	flags=" -${BASH_REMATCH[1]} ${BASH_REMATCH[2]}"
fi
if [[ $flags =~ ^.*\ (-[A-Za-z]*j|--jobs)(=?\ *([0-9]+))?\  ]]; then
	jobs=-j${BASH_REMATCH[3]:-$(getconf _NPROCESSORS_ONLN)}
fi
build_env() {	# build_env <host|cross> <command...>
	local v vars=()
	if [ "$1" = host ]; then
		for v in CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH; do
			[ -z "${!v}" ] || vars+=("$v=${!v}")
		done
	fi
	shift
	[ -z "$TMPDIR" ] || vars+=("TMPDIR=$TMPDIR")
	[ -z "$jobs" ] || vars+=("MAKEFLAGS=$jobs")
	env -i PATH="$PATH" HOME="$HOME" LC_ALL=C "${vars[@]}" "$@"
}
echo "building Linux i386 (log: $WORK/linux.log)"
build_env host make release GIT_REV= BUILD_DIR="$WORK/build" > "$WORK/linux.log" 2>&1 || die "the Linux build failed: $WORK/linux.log"
echo "building win32 (log: $WORK/win32.log)"
build_env cross ./cross-make-mingw.sh release GIT_REV= BUILD_DIR="$WORK/build" > "$WORK/win32.log" 2>&1 || die "the win32 build failed: $WORK/win32.log"
LIN=$WORK/build/release-linux-x86
WIN=$WORK/build/release-mingw32-x86

# --- a package: stage DIR, then the zip
crlf() { sed -i 's/\r*$/\r/' "$@"; }
stage() {	# stage <dir> <eol: lf|crlf> <osp server module to leave out> <files...>
	local dir=$1 eol=$2 other=$3 f
	shift 3
	mkdir -p "$dir"
	# an empty main/, for RtCW's pak files, which the zip can't carry
	mkdir "$dir/main"
	cp -a "$WORK/osp-zip/osp" "$dir/osp"
	rm -f "$dir/osp/$other"
	for f in "$@"; do
		cp "$f" "$dir/"
	done
	cp misc/osp/iortcwosp-server.cfg "$dir/osp/"
	cp COPYING.txt "$dir/"
	sed -e "s/@IORTCWOSP_VERSION@/$VERSION/g" -e "s/@IORTCWOSP_DATE@/$DATE/g" misc/osp/README-iortcwOSP.txt > "$dir/README-iortcwOSP.txt"
	if [ "$eol" = crlf ]; then
		crlf "$dir/README-iortcwOSP.txt" "$dir/COPYING.txt" "$dir/osp/iortcwosp-server.cfg"
	fi
	# iortcwOSP's files carry the release date; OSP's keep theirs. Every
	# folder gets the release date too: osp/ has changed, and unzip dates
	# a folder the OSP zip has no entry for by the clock. So every build
	# gives the same zip.
	for f in "$dir"/* "$dir/osp/iortcwosp-server.cfg"; do
		[ -d "$f" ] || touch -d "$DATE 12:00" "$f"
	done
	find "$dir" -type d -exec touch -d "$DATE 12:00" {} +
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
	"$LIN/iortcwOSP.x86" "$LIN/iortcwOSPded.x86" "$LIN/renderer_mp_opengl1_i386.so" "$LIN/renderer_mp_rend2_i386.so" \
	misc/osp/iortcwosp-server.sh
chmod 755 "$L/iortcwOSP.x86" "$L/iortcwOSPded.x86" "$L/iortcwosp-server.sh"
# stripped, keeping the release date (-p)
strip -p "$L/iortcwOSP.x86" "$L/iortcwOSPded.x86" "$L/renderer_mp_opengl1_i386.so" "$L/renderer_mp_rend2_i386.so"

W=$WORK/win32
stage "$W" crlf qagame.mp.i386.so \
	"$WIN/iortcwOSP.x86.exe" "$WIN/iortcwOSPded.x86.exe" "$WIN/renderer_mp_opengl1_x86.dll" "$WIN/renderer_mp_rend2_x86.dll" \
	"$WIN/SDL2.dll" "$WIN/OpenAL32.dll" misc/osp/iortcwosp-server.bat
# Stripped, keeping the release date. Not only for size: the client links
# code/libs/win32/libSDL2main.a, whose DWARF 5 debug sections an older MinGW
# ld (2.35, Debian 11's) puts first in the exe, at address 0, and Windows
# won't run that exe ("This app can't run on your PC"). SDL2.dll and
# OpenAL32.dll ship as the repository has them.
i686-w64-mingw32-strip -p "$W/iortcwOSP.x86.exe" "$W/iortcwOSPded.x86.exe" "$W/renderer_mp_opengl1_x86.dll" "$W/renderer_mp_rend2_x86.dll"

echo "packages:"
pack "$L" "$OUT/iortcwOSP-$VERSION-linux-i386.zip"
pack "$W" "$OUT/iortcwOSP-$VERSION-win32.zip"
touch -d "$DATE 12:00" "$OUT/iortcwOSP-$VERSION-linux-i386.zip" "$OUT/iortcwOSP-$VERSION-win32.zip"
