#!/bin/bash
for p in "$@"; do f="/mnt/user-data/uploads/Gran Turismo 4 (USA)/pieces/$p.bin"; want=52428800; [ $p = 101 ] && want=19169280
for i in $(seq 1 60); do [ "$(stat -c %s "$f" 2>/dev/null)" = $want ] && break; sleep 2; done
cp "$f" /opt/gt4gxm/gt4/pieces/ && echo "have $p"; done
