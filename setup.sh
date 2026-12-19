#!/bin/bash
set -e
R=$(cd "$(dirname "$0")" && pwd); Z=$1; ISO=$2; U=/opt/gt4gxm
[ -n "$Z" ] && Z=$(realpath "$Z"); [ -n "$ISO" ] && ISO=$(realpath "$ISO")
S=; [ -w /opt ] || [ -w $U ] || S=sudo
$S mkdir -p $U/gt4; [ -n "$S" ] && sudo chown "$(id -u):$(id -g)" $U $U/gt4
[ "$R" = $U/gt4vita ] || ln -sfn "$R" $U/gt4vita
[ -n "$Z" ] && unzip -q -o "$Z" -d $U/gt4
cp -r "$R"/gt4/. $U/gt4/
mkdir -p $U/gt4/out/live_gxm/art
cp "$R"/vita/package/make.py "$R"/vita/package/template.xml $U/gt4/out/live_gxm/
cp "$R"/vita/package/art/*.py $U/gt4/out/live_gxm/art/
[ ! -d $U/gt4/gen_hot ] || cp "$R"/gt4/native/*.cpp $U/gt4/gen_hot/
mkdir -p $U/gt4/out $U/gt4/elfs "$R"/out
[ -n "$ISO" ] && ln -sfn "$ISO" $U/gt4/gt4.iso
[ -e $U/gt4/core.elf ] || [ -z "$ISO" ] || python3 -I "$R"/gt4/unpack_core.py "$ISO" $U/gt4/core.elf
cd "$R" && tools/build_eefast.sh && ls -la out/eefast
[ -d /usr/local/vitasdk ] || echo "VitaSDK is missing: see HANDOFF.md, 5"
echo "ready: $R/gt4/measure/build_vita.sh 71"
