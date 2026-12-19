#!/bin/bash
. /opt/gt4gxm/gt4vita/vita_flags.sh; . /opt/gt4gxm/gt4vita/ee_flags.sh
cd /opt/gt4gxm/gt4; mkdir -p obj_ef
cat > Makefile.efvita <<MK
SRC := \$(wildcard gen_ef/*.cpp)
OBJ := \$(patsubst gen_ef/%.cpp,obj_ef/%.o,\$(SRC))
all: \$(OBJ)
obj_ef/%.o: gen_ef/%.cpp
	$VCXX $EEFLAGS -I/opt/gt4gxm/gt4/gen_ef -w -c \$< -o \$@.tmp && mv \$@.tmp \$@
MK
make -s -k -j${J:-2} -f Makefile.efvita
for o in obj_ef/*.o; do [ -f gen_ef/$(basename $o .o).cpp ] || rm $o; done
echo finished
