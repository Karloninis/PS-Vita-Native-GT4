#!/bin/bash
set -e
D=/opt/gt4gxm/gt4vita; H=/opt/gt4gxm/build/ref
$D/ps2test/build.sh
$D/out/eerecomp $D/ps2test/ps2test.elf --out $D/gen | tail -1
mkdir -p $H; cmake -S /opt/gt4gxm/snuri00/ps2-web-recomp -B $H -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++ > /dev/null
clang++ -std=gnu++20 -O2 -I$D/core/runtime/include -I$D/gen -I$D -w $D/host_test.cpp $D/gen_vu/*.cpp $D/gen/*.cpp /opt/gt4gxm/build/host/libps2runtime.a -lpthread -o $D/out/host_aot
