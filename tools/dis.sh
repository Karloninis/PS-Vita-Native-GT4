#!/bin/bash
mipsel-linux-gnu-objdump -D -z -b binary -EL -m mips:5900 --start-address=0x$1 --stop-address=0x$2 ${MEM:-/opt/gt4gxm/gt4/mem.bin} 2>&1 | grep -E "^ +[0-9a-f]+:" | sed 's/\t/ /g'
