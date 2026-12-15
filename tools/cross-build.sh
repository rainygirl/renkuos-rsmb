#!/bin/sh
# Cross-compiles the parts of R SMB that change from release to release - the
# RSMB program (settings window, mount helper, RSMB --watch) and the
# rsmb_volume userlandfs add-on - into dist/<arch>/, with RSMB's resources
# attached. Nothing has to run on Haiku itself. Every build uses a RenkuOS
# build tree inside a local Docker container, as R AppMarket's does:
#
#   tools/cross-build.sh arm64     gcc 13, the arm64 tree (haiku-builder)
#   tools/cross-build.sh x86_64    gcc 13, an x86_64 sysroot (haiku-chromium)
#   tools/cross-build.sh x86       the x86_gcc2 hybrid's modern x86 compiler
#                                  (secondary architecture; rsmb_x86 ships it)
#
# The private runtime does not change between releases and is linked, not
# rebuilt: libsmb2.so.1 and libuserlandfs_fuse.so come from the previous
# package, unpacked first with tools/unpack-hpkg.sh into dist/<arch>/base/.
# libsmb2's headers come from deps/libsmb2-4.0.0 (tools/build-smb-runtime.sh
# fetches and patches it; only its include/ is used here).
#
#   ARM64_CONTAINER   default haiku-builder
#   ARM64_GENERATED   default /root/renku-arm64-work/generated.arm64
#   X64_CONTAINER     default haiku-chromium
#   X64_SYSROOT       default /root/sysroot-x64
#   X64_CXX           default /root/gen-x64/cross-tools-x86_64/bin/x86_64-unknown-haiku-g++
#   X86_CONTAINER     default vaio-p-builder
#   X86_GENERATED     default /vaio-p/work/generated.x86_gcc2h
set -e

ARCH="$1"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$HERE/dist/$ARCH"
BASE="$OUT/base"

ARM64_CONTAINER="${ARM64_CONTAINER:-haiku-builder}"
ARM64_GENERATED="${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}"
X64_CONTAINER="${X64_CONTAINER:-haiku-chromium}"
X64_SYSROOT="${X64_SYSROOT:-/root/sysroot-x64}"
X64_CXX="${X64_CXX:-/root/gen-x64/cross-tools-x86_64/bin/x86_64-unknown-haiku-g++}"
X86_CONTAINER="${X86_CONTAINER:-vaio-p-builder}"
X86_GENERATED="${X86_GENERATED:-/vaio-p/work/generated.x86_gcc2h}"

case "$ARCH" in
	arm64|x86_64|x86) ;;
	*) echo "usage: $0 arm64|x86_64|x86" >&2; exit 1 ;;
esac
for f in apps/RSMB/lib/libsmb2.so.1 apps/RSMB/lib/libuserlandfs_fuse.so; do
	[ -f "$BASE/$f" ] || { echo "$0: no $BASE/$f -- run tools/unpack-hpkg.sh $ARCH <previous package> first" >&2; exit 1; }
done
[ -f "$HERE/deps/libsmb2-4.0.0/include/smb2/libsmb2.h" ] \
	|| { echo "$0: no deps/libsmb2-4.0.0 -- fetch and patch it (see tools/build-smb-runtime.sh)" >&2; exit 1; }

require_container() {
	docker exec "$1" true 2>/dev/null \
		|| { echo "container '$1' is not running" >&2; exit 1; }
}

sources() {
	( cd "$HERE" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - src tools/cross-compile.sh deps/libsmb2-4.0.0/include \
		-C "$BASE/apps/RSMB" lib/libsmb2.so.1 lib/libuserlandfs_fuse.so )
}

mkdir -p "$OUT"
rm -f "$OUT/RSMB" "$OUT/rsmb_volume"
case "$ARCH" in
arm64)
	require_container "$ARM64_CONTAINER"
	G="$ARM64_GENERATED"
	P="$G/objects/haiku/arm64/packaging/packages_build/minimum"
	sources | docker exec -i "$ARM64_CONTAINER" sh -c "
		set -e
		W=/tmp/rsmb-cross-\$\$
		mkdir -p \$W/sysroot/boot/system && cd \$W && tar xf -
		ln -sfn $P/hpkg_-haiku_devel.hpkg/contents/develop \$W/sysroot/boot/system/develop
		SYSLIBS=\$(ls -d $G/build_packages/gcc_syslibs-*-arm64/lib | head -1)
		CXX=\"$G/cross-tools-arm64/bin/aarch64-unknown-haiku-g++ --sysroot=\$W/sysroot\"
		SYSINC=
		FUSE=$P/hpkg_-haiku_devel.hpkg/contents/develop/headers/private/userlandfs/fuse
		LIBS=\"-L$P/hpkg_-haiku.hpkg/contents/lib -L$P/hpkg_-haiku_devel.hpkg/contents/develop/lib -L\$SYSLIBS\"
		export CXX SYSINC FUSE LIBS; sh tools/cross-compile.sh
		cd /; rm -rf \$W" \
		| tar xf - -C "$OUT"
	;;
x86_64)
	require_container "$X64_CONTAINER"
	sources | docker exec -i "$X64_CONTAINER" sh -c "
		set -e
		W=/tmp/rsmb-cross-\$\$; mkdir -p \$W && cd \$W && tar xf -
		CXX=\"$X64_CXX --sysroot=$X64_SYSROOT\"
		SYSINC=
		FUSE=$X64_SYSROOT/boot/system/develop/headers/userlandfs/fuse
		LIBS=\"-L$X64_SYSROOT/boot/system/develop/lib -L$X64_SYSROOT/boot/system/lib\"
		export CXX SYSINC FUSE LIBS; sh tools/cross-compile.sh
		cd /; rm -rf \$W" \
		| tar xf - -C "$OUT"
	;;
x86)
	require_container "$X86_CONTAINER"
	G="$X86_GENERATED"
	P="$G/objects/haiku/x86_gcc2/packaging/packages_build/regular"
	sources | docker exec -i "$X86_CONTAINER" sh -c "
		set -e
		W=/tmp/rsmb-cross-\$\$; mkdir -p \$W && cd \$W && tar xf -
		TOOLS=\$(ls -d $G/objects/linux/*/release/tools | head -1)
		export LD_LIBRARY_PATH=$G/objects/linux/lib
		mkdir -p syslibs
		for p in gcc_x86_syslibs_devel gcc_x86_syslibs; do
			\$TOOLS/package/package extract -C syslibs \$(ls $G/download/\$p-*.hpkg | head -1) >&2
		done
		S=\$W/sysroot/boot/system
		mkdir -p \$S/develop/lib
		ln -sfn $P/hpkg_-haiku_devel.hpkg/contents/develop/headers \$S/develop/headers
		cp -a $P/hpkg_-haiku_x86_devel.hpkg/contents/develop/lib/x86 \$S/develop/lib/
		ln -sfn $P/hpkg_-haiku_x86.hpkg/contents/lib \$S/lib
		X86DEV=$P/hpkg_-haiku_x86_devel.hpkg/contents/develop
		CXX=\"$G/cross-tools-x86/bin/i586-pc-haiku-g++ --sysroot=\$S/../.. -B\$S/develop/lib/x86/\"
		SYSINC=\"-I\$X86DEV/headers\"
		FUSE=$P/hpkg_-haiku_devel.hpkg/contents/develop/headers/private/userlandfs/fuse
		LIBS=\"-L\$S/develop/lib/x86 -L\$S/lib/x86 -L\$W/syslibs/develop/lib/x86 -L\$W/syslibs/lib/x86 -lstdc++ -lgcc_s\"
		export CXX SYSINC FUSE LIBS; sh tools/cross-compile.sh
		cd /; rm -rf \$W" \
		| tar xf - -C "$OUT"
	;;
esac

# Signature, version and flags of the program (resources; the add-on has none),
# attached with the arm64 tree's host rc/xres, which handle any Haiku ELF.
require_container "$ARM64_CONTAINER"
( cd "$HERE" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - resources/App.rdef -C "$OUT" RSMB ) \
	| docker exec -i "$ARM64_CONTAINER" sh -c "
		set -e
		W=/tmp/rsmb-res-\$\$; mkdir -p \$W && cd \$W && tar xf -
		T=$ARM64_GENERATED/objects/linux/arm64/release/tools
		RC=\$T/rc/rc; [ -x \$RC ] || RC=\$T/rc
		export LD_LIBRARY_PATH=$ARM64_GENERATED/objects/linux/lib
		\$RC -o app.rsrc resources/App.rdef >&2
		\$T/xres -o RSMB app.rsrc >&2
		tar cf - RSMB; cd /; rm -rf \$W" \
	| tar xf - -C "$OUT"
chmod +x "$OUT/RSMB" "$OUT/rsmb_volume"
file "$OUT/RSMB" "$OUT/rsmb_volume"
