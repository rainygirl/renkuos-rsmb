#!/bin/sh
# Unpacks a released R SMB package into dist/<arch>/base/, the starting point
# of tools/cross-build.sh (it links against the private runtime in there) and
# tools/make-hpkg.sh (which keeps the parts that did not change: libsmb2, the
# userlandfs runtime and the Network preferences add-on).
#
#   tools/unpack-hpkg.sh arm64|x86_64|x86 <rsmb package>
#
# Uses the Linux build of RenkuOS's `package` tool in a container.
#
#   CONTAINER      default haiku-builder
#   GENERATED      default /root/renku-arm64-work/generated.arm64
set -e

ARCH="$1"
HPKG="$2"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
CONTAINER="${CONTAINER:-haiku-builder}"
GENERATED="${GENERATED:-/root/renku-arm64-work/generated.arm64}"
case "$ARCH" in
	arm64|x86_64|x86) ;;
	*) echo "usage: $0 arm64|x86_64|x86 <rsmb package>" >&2; exit 1 ;;
esac
[ -f "$HPKG" ] || { echo "$0: no package $HPKG" >&2; exit 1; }

BASE="$HERE/dist/$ARCH/base"
REMOTE="/tmp/rsmb-unpack.$$"
rm -rf "$BASE"
mkdir -p "$BASE"
docker exec "$CONTAINER" mkdir -p "$REMOTE/root"
docker cp "$HPKG" "$CONTAINER:$REMOTE/base.hpkg"
# The Linux build of `package` writes the extracted files' attributes into
# its build tree's attribute emulation, <generated>/attributes/<inode>/,
# which keeps them after the files are deleted: whatever file gets one of
# those inodes next (in another package being made) would carry them. So the
# tool runs with a private copy of its libraries whose emulation uses an
# empty directory of this run, removed with it. The path in the library is
# replaced by one of the same length.
docker exec -i "$CONTAINER" sh -s "$GENERATED/objects/linux/lib" "$REMOTE" <<'EOS'
set -e
mkdir -p "$2/lib" && cp "$1"/*.so "$2/lib/"
old=$(grep -ao '/[[:alnum:]/._-]*/attributes' "$2/lib/libroot_build.so" | head -1)
new="$2/a"; while [ ${#new} -lt ${#old} ]; do new="${new}a"; done
[ -n "$old" ] && [ ${#new} -eq ${#old} ] || { echo "cannot redirect $old" >&2; exit 1; }
OLD=$old NEW=$new perl -0777 -pi -e 's/\Q$ENV{OLD}\E\0/$ENV{NEW}\0/' "$2/lib/libroot_build.so"
grep -q "$new" "$2/lib/libroot_build.so" && mkdir "$new"
EOS
docker exec "$CONTAINER" sh -c "
	export LD_LIBRARY_PATH='$REMOTE/lib'
	$GENERATED/objects/linux/arm64/release/tools/package/package extract -C '$REMOTE/root' '$REMOTE/base.hpkg'
	cd '$REMOTE/root' && tar cf - .; rm -rf '$REMOTE'" \
	| tar xf - -C "$BASE"
echo "$BASE"
