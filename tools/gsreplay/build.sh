#!/bin/bash
D=/opt/gt4gxm/gt4vita; O=$D/build_x86/gsreplay; mkdir -p $O
F="-std=gnu++20 -O2 -g -w -DPS2_HW -I$D/core/runtime/include -I$D/core/runtime/src -I$D/tools/gsreplay"
for f in core/runtime/src/gs/gs.cpp core/runtime/src/gs/gif.cpp core/runtime/src/gs/raster.cpp core/runtime/src/gs/queue.cpp core/runtime/src/gs/fast.cpp tools/gsreplay/gl_backend.cpp tools/gsreplay/replay.cpp; do
  o=$O/$(basename $f .cpp).o
  [ $o -nt $D/$f ] && [ $o -nt $D/core/runtime/src/gs/fast.hpp ] && [ $o -nt $D/core/runtime/src/gs/fast_shaders.hpp ] || clang++ $F -c $D/$f -o $o || exit 1
done
clang++ $O/*.o -o $D/out/gsreplay -lEGL -lGLESv2 -lpthread
