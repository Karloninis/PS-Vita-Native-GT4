#!/bin/bash
T=/opt/gt4gxm/gt4/gen_new_touch; D=${1:-/opt/gt4gxm/gt4/gen_touch}; rm -rf $T; mkdir -p $T $D
HOOKS=(--hook 33D970 "(!(e & 1u) && (ps2::touch_part(0x33D970), false)) || ps2::leave_out_picture(CPU)"
  --inside 4A126C "if (ps2::send_picture(r5, LD32((p17 + 4)))) goto L_004A1288;" --inside 54D8C8 "BUDGET -= 6000;")
for a in $(cat /opt/gt4gxm/gt4/parts.txt); do [ $a = 33D970 ] || HOOKS+=(--hook $a "!(e & 1u) && (ps2::touch_part(0x$a), false)"); done
cd /opt/gt4gxm/gt4 && ./gen_ef.sh $T --seen /opt/gt4gxm/gt4/seen.txt --often 100000 "${HOOKS[@]}"
[ -e $T/table.cpp ] || { echo "the translation failed"; exit 1; }
for f in $T/*; do cmp -s $f $D/$(basename $f) || { echo "changed: $(basename $f)"; cp $f $D/; }; done | wc -l
