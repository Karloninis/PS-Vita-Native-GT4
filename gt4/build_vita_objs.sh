#!/bin/bash
. /opt/gt4gxm/gt4vita/vita_flags.sh
cd /opt/gt4gxm/gt4
GF="${VFLAGS//-I$ROOT\/gen /-I/opt/gt4gxm/gt4/gen_vita } ${OPT:--O1}"
cat > Makefile.vita <<MK
SRC := \$(wildcard gen_vita/*.cpp)
OBJ := \$(patsubst gen_vita/%.cpp,obj_vita/%.o,\$(SRC))
all: \$(OBJ)
obj_vita/%.o: gen_vita/%.cpp
	$VCXX $GF -w -c \$< -o \$@.tmp && mv \$@.tmp \$@
MK
make -s -k -j2 -f Makefile.vita
echo finished
