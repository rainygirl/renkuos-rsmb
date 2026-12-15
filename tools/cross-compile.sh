#!/bin/sh
# Runs inside a build container (see tools/cross-build.sh), in a directory
# holding src/, deps/libsmb2-4.0.0/include and lib/ (the runtime to link
# against). Needs CXX, SYSINC (extra system include flags), FUSE (the
# directory of fuse.h) and LIBS (library search flags). Writes RSMB and
# rsmb_volume to standard output as a tar stream.
set -e
CXXFLAGS="-O2 -std=c++17 -pthread -Wall -Wno-multichar -D_DEFAULT_SOURCE"
APP="$CXXFLAGS -Isrc -Ideps/libsmb2-4.0.0/include"
VOL="$CXXFLAGS -fPIC -D_FILE_OFFSET_BITS=64 -DB_USE_POSITIVE_POSIX_ERRORS -DRSMB_FUSE -Isrc -Isrc/volume -Ideps/libsmb2-4.0.0/include -I$FUSE"
mkdir -p o
for n in Location Discovery Client; do
	$CXX $SYSINC $APP -c src/$n.cpp -o o/$n.o >&2
	$CXX $SYSINC $VOL -c src/$n.cpp -o o/volume-$n.o >&2
done
$CXX $SYSINC $APP -c src/volume/Manager.cpp -o o/Manager.o >&2
$CXX $SYSINC $APP -c src/volume/Watch.cpp -o o/Watch.o >&2
$CXX $SYSINC $VOL -c src/volume/FileSystem.cpp -o o/FileSystem.o >&2
$CXX -o RSMB o/Manager.o o/Watch.o o/Location.o o/Discovery.o o/Client.o -Xlinker -soname=_APP_ \
	-Llib $LIBS -l:libsmb2.so.1 -lnetwork -lbsd -lbe -ltracker -pthread >&2
$CXX -shared -o rsmb_volume o/FileSystem.o o/volume-Location.o o/volume-Discovery.o o/volume-Client.o \
	-Xlinker -soname=_APP_ -Llib $LIBS -l:libuserlandfs_fuse.so -l:libsmb2.so.1 -lnetwork \
	-lposix_error_mapper -lbe -pthread >&2
tar cf - RSMB rsmb_volume
