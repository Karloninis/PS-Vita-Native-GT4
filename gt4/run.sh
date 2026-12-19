#!/bin/bash
cd /opt/gt4gxm/gt4; F=$1; E=$2; shift 2; rm -f shots/*
PS2_VU_RECORD=/opt/gt4gxm/gt4/vu1 timeout ${T:-170} ${BIN:-./ps2run} core.elf --ntsc --disc gt4.iso --misses misses.txt --memcard card.ps2 --frames $F --frames-dir shots --frame-every $E "$@" > run.log 2>&1
grep -E "MISSING|halted|missing code|stopped" run.log | tail -3 | cut -c1-200; ls shots | tail -1; wc -l < misses.txt 2>/dev/null; ls vu1 | wc -l
