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
docker exec "$CONTAINER" sh -c "
	export LD_LIBRARY_PATH=$GENERATED/objects/linux/lib
	$GENERATED/objects/linux/arm64/release/tools/package/package extract -C '$REMOTE/root' '$REMOTE/base.hpkg'
	cd '$REMOTE/root' && tar cf - .; rm -rf '$REMOTE'" \
	| tar xf - -C "$BASE"
echo "$BASE"
