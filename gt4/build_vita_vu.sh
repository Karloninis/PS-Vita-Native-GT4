#!/bin/bash
. /opt/gt4gxm/gt4vita/vita_flags.sh
mkdir -p /opt/gt4gxm/gt4/obj_vita_vu
cat > /opt/gt4gxm/gt4/Makefile.vitavu <<MK
SRC := \$(wildcard /opt/gt4gxm/gt4/gen_vu_vita/*.cpp)
OBJ := \$(patsubst /opt/gt4gxm/gt4/gen_vu_vita/%.cpp,/opt/gt4gxm/gt4/obj_vita_vu/%.o,\$(SRC))
all: \$(OBJ)
/opt/gt4gxm/gt4/obj_vita_vu/%.o: /opt/gt4gxm/gt4/gen_vu_vita/%.cpp
	$VCXX $VUFLAGS -w -c \$< -o \$@.tmp && mv \$@.tmp \$@
MK
make -s -k -j2 -f /opt/gt4gxm/gt4/Makefile.vitavu
$VCXX $VUFLAGS -w -c /opt/gt4gxm/gt4/gen_vu0/vu0.cpp -o /opt/gt4gxm/gt4/obj_vita_vu/vu0.o
echo finished
