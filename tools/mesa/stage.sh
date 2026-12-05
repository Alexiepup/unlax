#!/bin/sh
# stage.sh - build the Mesa test program and gather what it loads at run time.
#
# Runs inside localhost/unlax-mesa-build:1 after build.sh.  Writes:
#   /out/linux-mesa.elf   the triangle test, a glibc ET_EXEC with its
#                         interpreter at /lib64/ld-linux-x86-64.so.2
#   /out/root/lib64/...   every shared library the test loads, under the
#                         name the dynamic linker asks for (glibc searches
#                         /lib64 and /usr/lib64 by default)
#   /out/root/usr/share/drirc.d   Mesa's driver configuration files
#
# The root tree is copied onto the LaxFS volume by the Makefile (mesa rule).
set -eu

DEST=/out/dest
ROOT=/out/root
LIB=$ROOT/lib64

rm -rf "$ROOT" /out/linux-mesa.elf
mkdir -p "$LIB" "$ROOT/usr/share"

gcc -no-pie -O2 -Wall -I"$DEST/usr/include" -o /out/linux-mesa.elf \
	/work/examples/mesa/triangle.c \
	-L"$DEST/usr/lib64" -Wl,-rpath-link,"$DEST/usr/lib64" \
	-Wl,--dynamic-linker=/lib64/ld-linux-x86-64.so.2 -lEGL

# The closure, as the dynamic linker finds it with Mesa's libraries in place.
# The interpreter's line gives its path, not a soname (ldd prints it with no
# arrow when that path exists): it is kept under its base name, which is
# where the executable asks for it.
LD_LIBRARY_PATH="$DEST/usr/lib64" ldd /out/linux-mesa.elf | awk '
	/=>/ && $3 ~ /^\// { n = $1; sub(".*/", "", n); print n, $3 }
	/^[[:space:]]\/[^ ]* \(/ { n = $1; sub(".*/", "", n); print n, $1 }
' | while read -r soname path; do
	cp -L "$path" "$LIB/$soname"
done

# libgallium is loaded by libEGL under its versioned name.
cp -L "$DEST/usr/lib64/libgallium-27.0.0-devel.so" "$LIB/"

cp -r "$DEST/usr/share/drirc.d" "$ROOT/usr/share/"

echo "staged: $(ls "$LIB" | wc -l) libraries, $(du -sh "$ROOT" | cut -f1)"
ls "$LIB"
