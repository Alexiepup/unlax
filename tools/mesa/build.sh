#!/bin/sh
# build.sh - build Mesa's software renderer and install it under /out/dest.
#
# Runs inside localhost/unlax-mesa-build:1 (see tools/mesa/Containerfile).
# The Mesa source is mounted read-only at /src.  Meson writes into the
# source tree (subprojects/packagecache), so the build works on a copy in
# /out, which also holds the meson build directory and the install tree.
#
# The result: EGL (its surfaceless platform is always built) with the softpipe Gallium
# driver, linked into libEGL.so.1 and libgallium-27.0.0-devel.so.  GLVND
# and LLVM are left out, so GL entry points come from eglGetProcAddress.
set -eu

cd /out
rm -rf build dest src
cp -a /src /out/src
meson setup build /out/src \
	--prefix=/usr --buildtype=release \
	-Dplatforms= \
	-Dgallium-drivers=softpipe \
	-Dvulkan-drivers= \
	-Dglx=disabled \
	-Dglvnd=disabled \
	-Dllvm=disabled \
	-Dgbm=disabled \
	-Dgles1=disabled -Dgles2=disabled
ninja -C build
meson install -C build --destdir /out/dest
