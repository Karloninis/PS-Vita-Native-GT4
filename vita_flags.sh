export VITASDK=/usr/local/vitasdk PATH=/usr/local/vitasdk/bin:$PATH
ROOT=/opt/gt4gxm/gt4vita
VCXX=arm-vita-eabi-g++
VFLAGS="-std=gnu++20 -O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -DPS2_FAST_FLOAT -DPS2_VITA -DPS2_GPU_VU -DPS2_HW -ffp-contract=off -fno-math-errno -fno-trapping-math -frounding-math -I$ROOT/core/runtime/include -I$ROOT/core/runtime/src -I$ROOT/core/recomp -I$ROOT/gen -I$ROOT"
VUFLAGS="$VFLAGS -O3 -funsafe-math-optimizations -fno-associative-math -fno-reciprocal-math -fsigned-zeros -fno-tree-vectorize -fno-rounding-math"
