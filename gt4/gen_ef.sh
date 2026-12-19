#!/bin/bash
cd /opt/gt4gxm/gt4vita && mkdir -p $1 && out/eefast /opt/gt4gxm/gt4/core.elf "$@" --never-returns 5BD650 --anywhere /opt/gt4gxm/gt4/anywhere.txt 2>&1 | grep -v "functions written"
