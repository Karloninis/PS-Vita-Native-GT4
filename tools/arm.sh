#!/bin/bash
cd /opt/gt4gxm/gt4vita; . ./vita_flags.sh; . ./ee_flags.sh; G=${2:-/tmp/ef}; A=$(printf %08X 0x$1)
{ echo '#include "functions.hpp"'; echo 'namespace gen {'; tools/fn.sh $1 $G; echo '}'; } > /tmp/arm/one.cpp
arm-vita-eabi-g++ $EEFLAGS $3 -I$G -w -c /tmp/arm/one.cpp -o /tmp/arm/one.o && arm-vita-eabi-objdump -dr --no-show-raw-insn /tmp/arm/one.o | sed -n '/^[0-9a-f]* </,$p' | cut -c1-110
