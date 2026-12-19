#!/bin/bash
set -e
. "$(dirname "$0")/../../vita_flags.sh"
D=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); 
arm-vita-eabi-gcc -Wl,-q -nostdlib -std=gnu11 -O2 -Wall -Wextra -mcpu=cortex-a9 -mthumb -fno-builtin $D/plugin.c -o $T/plugin.elf -ltaihenForKernel_stub -lgcc
arm-vita-eabi-strip -g $T/plugin.elf
vita-elf-create -e $D/exports.yml $T/plugin.elf $T/plugin.velf > $T/log 2>&1 || { cat $T/log; exit 1; }
vita-make-fself -c $T/plugin.velf $1
ls -la $1; rm -r $T
