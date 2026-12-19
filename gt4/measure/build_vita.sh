#!/bin/bash
export VITASDK=/usr/local/vitasdk PATH=/usr/local/vitasdk/bin:$PATH ORDER="-Wl,--section-ordering-file=/opt/gt4gxm/gt4/order.ld" OBJ=obj_hot
N=$1; grep -q "GT4-GXM, test $N\"" /opt/gt4gxm/gt4vita/vita/game.cpp || { echo "the version in game.cpp is another"; exit 1; }
cd /opt/gt4gxm/gt4; make -s -j2 -f Makefile.hot > /tmp/hot.log 2>&1 || { tail -5 /tmp/hot.log; echo "the translation did not compile"; exit 1; }
for f in gen_hot/*.cpp; do o=obj_hot/$(basename $f .cpp).o; [ $o -nt $f ] || { echo "$o is old"; exit 1; }; done
(time ./link_vita.sh GT4-GXM-test$N) > /tmp/link.log 2>&1 || { tail -5 /tmp/link.log; exit 1; }
grep -i "error" /tmp/link.log && exit 1
cp app_vita/app.elf elfs/test$N.elf; ls -la out/GT4-GXM-test$N.vpk; date
