#!/bin/bash
export GENS="$(ls /opt/gt4gxm/gt4/${2:-ef_pc}/*.o | tr '\n' ' ')"
[ -e /opt/gt4gxm/gt4/gen_iop/iop_pc.o ] && [ -z "$NOIOP" ] && export GENS="$GENS /opt/gt4gxm/gt4/gen_iop/iop_pc.o"
[ -z "$OLD" ] && export EE=fast
cd /opt/gt4gxm/gt4vita; rm -f out/${1:-live_ef}; tools/live/build.sh ${1:-live_ef} $3 2>&1 | grep -E "error|undefined|multiple|warning" | sort | uniq -c | sort -rn | head -20
