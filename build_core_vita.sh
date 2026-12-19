#!/bin/bash
. /opt/gt4gxm/gt4vita/vita_flags.sh
O=$ROOT/build_vita/core; mkdir -p $O
cat > $O/Makefile <<MK
SRC := $(cd $ROOT/core && ls runtime/src/*.cpp runtime/src/ipu/*.cpp runtime/src/gs/*.cpp runtime/src/iop/*.cpp recomp/r5900.cpp | grep -v /dispatch.cpp | tr '\n' ' ')
OBJ := \$(patsubst %.cpp,$O/%.o,\$(subst /,_,\$(SRC))) $O/thunks_arm.o $O/thunks_ee.o
all: $O/libps2core.a
$O/libps2core.a: \$(OBJ)
	rm -f \$@; arm-vita-eabi-gcc-ar rcs \$@ \$(OBJ)
$O/thunks_%.o: $ROOT/core/runtime/src/thunks_%.S
	arm-vita-eabi-gcc -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -c \$< -o \$@
define rule
$O/\$(patsubst %.cpp,%.o,\$(subst /,_,\$(1))): $ROOT/core/\$(1) \$(wildcard $ROOT/core/runtime/include/ps2/*.hpp) \$(wildcard $ROOT/core/runtime/src/*.hpp) \$(wildcard $ROOT/core/runtime/src/gs/*.hpp)
	$VCXX \$(if \$(findstring kernels,\$(1)),$VUFLAGS,$VFLAGS) -Wall -Wextra -Wno-psabi -Wno-class-memaccess -c \$\$< -o \$\$@
endef
\$(foreach s,\$(SRC),\$(eval \$(call rule,\$(s))))
MK
make -s -j2 -f $O/Makefile
