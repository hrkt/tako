#!/bin/sh
# build-tako.sh -- tako を IwaC でビルドする
#
#   sh build-tako.sh     → tako.elf (このディレクトリ)
#
# 経路は nami と同じ: iwac --kosaba --elf (ELF オブジェクト
# .eo) → nori (リンク)。ツールチェーンの場所は IWAC_DIR
# で差し替え可能 (既定は ~/workspace/iwac/iwac)。iwac /
# nori のバイナリが無ければ、それぞれの build.sh で作る。
#
# 成果物 tako.elf は KosabaOS のユーザープログラム。
# KosabaOS 側へ組み込むときは、KosabaOS の build が
# 「素材がそろっているときだけ取り込む」流儀で拾う
# (検証時の足場は KosabaOS ブランチ tako-impl にある。
# doc/design.md)
set -e
cd "$(dirname "$0")"

IWAC_DIR=${IWAC_DIR:-$HOME/workspace/iwac/iwac}
if [ ! -x "$IWAC_DIR/iwac" ]; then
    (cd "$IWAC_DIR" && ./build.sh)
fi
if [ ! -x "$IWAC_DIR/nori/nori" ]; then
    (cd "$IWAC_DIR/nori" && ./build.sh)
fi

"$IWAC_DIR/iwac" --kosaba --elf tako.c > tako.eo
"$IWAC_DIR/nori/nori" tako.eo > tako.elf
rm -f tako.eo
ls -l tako.elf
