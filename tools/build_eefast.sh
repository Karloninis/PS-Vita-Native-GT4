#!/bin/bash
cd /opt/gt4gxm/gt4vita && clang++ -std=c++20 -O2 -Wall -Wextra -Wno-missing-field-initializers -Icore/runtime/include -Icore/recomp core/recomp/eefast.cpp core/recomp/analysis.cpp core/recomp/elf.cpp core/recomp/r5900.cpp -o out/eefast 2>&1 | grep -E "error|warning" -A3 | head -${1:-30}
