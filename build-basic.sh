#!/bin/sh
# build-basic.sh -- msbasic の KosabaOS (tako) ターゲットを
# ビルドして basic.bin を作る
#
#   sh build-basic.sh    → basic.bin (このディレクトリ)
#
# 前提: mist64/msbasic の clone と cc65 のバイナリ。
# 他人のソースツリーはこのリポジトリに入れない
# 方針なので、msbasic は作業コピー (MSBASIC_WORK) へ
# 写してから KosabaOS 用ターゲットを足し、cc65 で
# 組み立てる (doc/design.md)。
#
# 環境変数:
#   MSBASIC_DIR  msbasic の clone (既定 ~/workspace/tako-scratch/msbasic)
#   MSBASIC_WORK 作業コピー置き場 (既定 ~/workspace/tako-scratch/msbasic-kosaba)
#   CC65_DIR     cc65 の bin がある場所 (無ければ PATH から探す)
#
# ターゲット "kosaba" の中身 (OSI 版を土台にした新規
# ターゲット。OSI そのものにしない理由は iscntc / inline の
# OSI 専用コード (GETLN の ora #$80 など) を避けるため):
#   defines_kosaba.s  defines_osi.s と同じ値 (配置 $A000、
#                     モニタ $FFEB/$FFEE/$FFF1/$FFF4/$FFF7)
#   kosaba.cfg        osi.cfg と同じ (BASROM $A000、$3F00)
#   header.s          KOSABA のとき先頭に jmp COLD_START
#                     (入口 = $A000 に固定する)
#   iscntc.s          KOSABA のとき osi_iscntc.s を使う
#   init.s            バナーは OSI の元の文面
#                     "OSI 6502 BASIC" のまま出す
#                     (TAKO 名乗りは 2026-12-05 に撤回)
set -e
cd "$(dirname "$0")"

MSBASIC_DIR=${MSBASIC_DIR:-$HOME/workspace/tako-scratch/msbasic}
MSBASIC_WORK=${MSBASIC_WORK:-$HOME/workspace/tako-scratch/msbasic-kosaba}
if [ -n "${CC65_DIR:-}" ]; then
    CA65="$CC65_DIR/ca65"
    LD65="$CC65_DIR/ld65"
else
    CA65=ca65
    LD65=ld65
fi

if [ ! -f "$MSBASIC_DIR/msbasic.s" ]; then
    echo "build-basic: msbasic not found at $MSBASIC_DIR" >&2
    echo "  git clone https://github.com/mist64/msbasic.git $MSBASIC_DIR" >&2
    exit 1
fi

rm -rf "$MSBASIC_WORK"
cp -r "$MSBASIC_DIR" "$MSBASIC_WORK"
cd "$MSBASIC_WORK"

# --- KosabaOS 用ターゲットのファイルを追加 ---
cp defines_osi.s defines_kosaba.s
cp osi.cfg kosaba.cfg

# --- 既存ファイルへの最小パッチ (アンカーが無ければ失敗) ---
python3 - <<'PYEOF'
import sys

def patch(path, old, new):
    s = open(path).read()
    if old not in s:
        print("build-basic: anchor not found in", path)
        sys.exit(1)
    open(path, "w").write(s.replace(old, new, 1))

patch("defines.s",
""".elseif .def(osi)
OSI := 1
.include "defines_osi.s"
""",
""".elseif .def(osi)
OSI := 1
.include "defines_osi.s"
.elseif .def(kosaba)
KOSABA := 1
.include "defines_kosaba.s"
""")

patch("header.s",
""".ifdef AIM65
        jmp     COLD_START
""",
""".ifdef KOSABA
        jmp     COLD_START
.endif

.ifdef AIM65
        jmp     COLD_START
""")

patch("iscntc.s",
""".ifdef OSI
.include "osi_iscntc.s"
.endif
""",
""".ifdef OSI
.include "osi_iscntc.s"
.endif
.ifdef KOSABA
.include "osi_iscntc.s"
.endif
""")

patch("init.s",
"""QT_BASIC:
  .ifdef OSI
        .byte   "OSI 6502 BASIC VERSION 1.0 REV 3.2"
  .endif
""",
"""QT_BASIC:
  .ifdef OSI
        .byte   "OSI 6502 BASIC VERSION 1.0 REV 3.2"
  .endif
  .ifdef KOSABA
        .byte   "OSI 6502 BASIC VERSION 1.0 REV 3.2"
  .endif
""")
print("build-basic: kosaba target patched in")
PYEOF

# --- ビルド (make.sh と同じ流儀) ---
mkdir -p tmp
"$CA65" -D kosaba msbasic.s -o tmp/kosaba.o
"$LD65" -C kosaba.cfg tmp/kosaba.o -o tmp/kosaba.bin -Ln tmp/kosaba.lbl

cp tmp/kosaba.bin "$OLDPWD/basic.bin"
ls -l "$OLDPWD/basic.bin"
grep "COLD_START" tmp/kosaba.lbl || true
