#!/bin/bash
set -e
D=/opt/gt4gxm/gt4vita; O=$D/build_x86; mkdir -p $O
F="-std=gnu++20 -O2 -DPS2_GPU_VU -I$D/core/runtime/include -I$D/core/runtime/src -I$D/core/recomp -I$D/gen -I$D -w"
cat > $O/Makefile <<MK
SRC := $(cd $D/core && ls runtime/src/*.cpp runtime/src/ipu/*.cpp runtime/src/gs/*.cpp runtime/src/iop/*.cpp recomp/r5900.cpp | tr '\n' ' ')
OBJ := \$(patsubst %.cpp,$O/%.o,\$(subst /,_,\$(SRC)))
GEN := \$(patsubst $D/gen/%.cpp,$O/gen_%.o,\$(wildcard $D/gen/*.cpp)) \$(patsubst $D/gen_vu/%.cpp,$O/genvu_%.o,\$(wildcard $D/gen_vu/*.cpp))
HDR := \$(wildcard $D/core/runtime/include/ps2/*.hpp) \$(wildcard $D/core/runtime/src/*.hpp) \$(wildcard $D/core/runtime/src/gs/*.hpp)
$D/out/gpu_test: \$(OBJ) \$(GEN) $O/gpu_test.o
	clang++ \$^ -o \$@ -lpthread
$O/gpu_test.o: $D/gpu_test.cpp $D/vita/shaders/car_v.inl \$(HDR)
	clang++ $F -c \$< -o \$@
$O/gen_%.o: $D/gen/%.cpp \$(HDR)
	clang++ $F -c \$< -o \$@
$O/genvu_%.o: $D/gen_vu/%.cpp \$(HDR)
	clang++ $F -c \$< -o \$@
define rule
$O/\$(patsubst %.cpp,%.o,\$(subst /,_,\$(1))): $D/core/\$(1) \$(HDR)
	clang++ $F -c \$\$< -o \$\$@
endef
\$(foreach s,\$(SRC),\$(eval \$(call rule,\$(s))))
MK
make -s -j2 -f $O/Makefile
