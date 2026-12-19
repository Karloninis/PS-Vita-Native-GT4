#!/bin/bash
T=/opt/gt4gxm/gt4/gen_new_hot; D=${1:-/opt/gt4gxm/gt4/gen_ef}; rm -rf $T; mkdir -p $T $D
. /opt/gt4gxm/gt4/hooks.sh; cd /opt/gt4gxm/gt4 && ./gen_ef.sh $T --seen /opt/gt4gxm/gt4/seen.txt --often 100000 "${HOOKS[@]}"
cp native/*.cpp $T/
[ -e $T/table.cpp ] || { echo "the translation failed"; exit 1; }
for f in $T/*; do cmp -s $f $D/$(basename $f) || { echo "changed: $(basename $f)"; cp $f $D/; }; done
for f in $D/*; do [ -e $T/$(basename $f) ] || { echo "gone: $(basename $f)"; rm $f; }; done
