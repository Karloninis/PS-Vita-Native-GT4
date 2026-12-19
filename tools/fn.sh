#!/bin/bash
G=${2:-/tmp/ef}; A=$(printf %08X 0x$1); F=$(grep -l "^u32 f_$A(u32 e) {" $G/part_*.cpp) || exit 1
awk -v a="u32 f_$A(u32 e) {" '$0==a {on=1} on {print} on && /^}/ {exit}' $F
