#!/bin/sh
# Makes the package from dist/<arch>/: the unpacked previous release in base/
# (tools/unpack-hpkg.sh) with RSMB and rsmb_volume from tools/cross-build.sh,
# and the launch job, install scripts and READMEs of this checkout.
#
#   tools/make-hpkg.sh arm64|x86_64|x86 [version]
#
#   arm64, x86_64   rsmb-<version>-<arch>.hpkg
#   x86             rsmb_x86-<version>-x86_gcc2.hpkg
#
# The version defaults to packaging/VERSION. Writes dist/<name>-<version>-<arch>.hpkg
# with the Linux build of RenkuOS's `package` tool in a container.
#
#   COMPRESSION    package heap compression: default zlib for arm64 (as the
#                  published arm64 packages), the tool's default otherwise
#   CONTAINER      default haiku-builder
#   PACKAGE_TOOL   default: the arm64 build tree's
set -e

ARCH="$1"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="${2:-$(cat "$HERE/packaging/VERSION")}"
CONTAINER="${CONTAINER:-haiku-builder}"
GENERATED="${GENERATED:-/root/renku-arm64-work/generated.arm64}"
PACKAGE_TOOL="${PACKAGE_TOOL:-$GENERATED/objects/linux/arm64/release/tools/package/package}"

case "$ARCH" in
	arm64) NAME=rsmb; PKGARCH=arm64; REQUIRES=haiku; VOLDIR=add-ons/userlandfs ;;
	x86_64) NAME=rsmb; PKGARCH=x86_64; REQUIRES='haiku\n\tuserland_fs'; VOLDIR=add-ons/userlandfs ;;
	x86) NAME=rsmb_x86; PKGARCH=x86_gcc2; REQUIRES='haiku_x86\n\tuserland_fs'; VOLDIR=add-ons/x86/userlandfs ;;
	*) echo "usage: $0 arm64|x86_64|x86 [version]" >&2; exit 1 ;;
esac
[ "$ARCH" = arm64 ] && COMPRESSION="${COMPRESSION:-zlib}"
case "$VERSION" in
	*-*) ;;
	*) echo "$0: the version needs a revision, as in 0.5.0-1" >&2; exit 1 ;;
esac

OUT="$HERE/dist/$ARCH"
for f in base/apps/RSMB/userlandfs_server base/apps/RSMB/lib/libsmb2.so.1 RSMB rsmb_volume; do
	[ -f "$OUT/$f" ] || { echo "$0: no $OUT/$f (see the header of this script)" >&2; exit 1; }
done

FILE="$NAME-$VERSION-$PKGARCH.hpkg"
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/rsmb-hpkg.XXXXXX")"
REMOTE="/tmp/rsmb-hpkg.$$"
trap 'rm -rf "$STAGE"; docker exec "$CONTAINER" rm -rf "$REMOTE" 2> /dev/null' EXIT

D="$STAGE/root"
mkdir -p "$D"
( cd "$OUT/base" && tar cf - . ) | ( cd "$D" && tar xf - )
rm -f "$D/.PackageInfo"
rm -rf "$D/documentation/packages"
mkdir -p "$D/documentation/packages/$NAME" "$D/data/user_launch" "$D/boot/post-install" "$D/boot/pre-uninstall"
cp "$OUT/RSMB" "$D/apps/RSMB/RSMB"
cp "$OUT/rsmb_volume" "$D/$VOLDIR/rsmb_volume"
cp "$HERE/packaging/rsmb.launch" "$D/data/user_launch/rsmb"
cp "$HERE/packaging/post-install.sh" "$D/boot/post-install/rsmb.sh"
cp "$HERE/packaging/pre-uninstall.sh" "$D/boot/pre-uninstall/rsmb.sh"
cp "$HERE"/LICENSE "$HERE"/README*.md "$D/documentation/packages/$NAME/"
find "$D" -type d -exec chmod 755 {} +
find "$D/data" "$D/documentation" -type f -exec chmod 644 {} +
chmod 755 "$D/apps/RSMB/RSMB" "$D/$VOLDIR/rsmb_volume" "$D/boot/post-install/rsmb.sh" \
	"$D/boot/pre-uninstall/rsmb.sh"

awk -v name="$NAME" -v version="$VERSION" -v provides="${VERSION%-*}" -v arch="$PKGARCH" \
	-v requires="$REQUIRES" '{
		gsub(/@NAME@/, name); gsub(/@VERSION@/, version); gsub(/@PROVIDES_VERSION@/, provides)
		gsub(/@ARCH@/, arch); gsub(/@REQUIRES@/, requires); print
	}' "$HERE/packaging/PackageInfo.in" > "$D/.PackageInfo"

docker exec "$CONTAINER" mkdir -p "$REMOTE/root"
COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -cf - -C "$D" . \
	| docker exec -i "$CONTAINER" tar xf - --no-same-owner -C "$REMOTE/root"
# The Linux build of `package` reads file attributes from its build tree's
# attribute emulation, <generated>/attributes/<inode>/, which keeps the
# attributes of deleted files: a staged file that gets a reused inode would
# carry another file's type, signature or icon into the package. So the
# tool runs with a private copy of its libraries whose emulation uses an
# empty directory of this run: the package carries no file attributes (the
# programs' signatures, names and icons are their resources), and the
# shared database is neither read nor changed. The path in the library is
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
	set -e
	export LD_LIBRARY_PATH='$REMOTE/lib'
	cd '$REMOTE/root' && '$PACKAGE_TOOL' create -q ${COMPRESSION:+-z $COMPRESSION} '../$FILE'
	if '$PACKAGE_TOOL' list -a '../$FILE' | grep -q '^ *<'; then
		echo 'the package has file attributes:' >&2
		'$PACKAGE_TOOL' list -a '../$FILE' | grep -B1 '^ *<' >&2; exit 1
	fi"
docker cp "$CONTAINER:$REMOTE/$FILE" "$HERE/dist/$FILE"
echo "$HERE/dist/$FILE"
