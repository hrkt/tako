# tako

6502 エミュレータ。KosabaOS のユーザープログラムとして
動き、その上で Microsoft BASIC（mist64/msbasic）を
対話させるのが最初の到達点で、2026-12-03 に QEMU virt
上の KosabaOS で達成した（起動バナー、PRINT、FOR、
INPUT、LOAD/SAVE の /sd 往復まで確認済み）。

名前は 8 本足 = 8bit の洒落。KosabaOS、Nish、nami、
Karei、shirasu、Ikesu と並ぶ海の名前の系譜。

## 構成

- `tako.c` — 6502 コアとモニタコールの横取り、移植層。
  IwaC（自作 C サブセットコンパイラ）の範囲で書いてあり、
  ホストの gcc でもそのままコンパイルできる
  （検証用ハーネスも同じソースから作る）
- `build-tako.sh` — IwaC で `tako.elf`（KosabaOS 用
  ELF）をビルドする。ツールチェーンは IWAC_DIR で
  差し替え可能（既定は ~/workspace/iwac/iwac）
- `build-basic.sh` — msbasic に kosaba ターゲットを
  足して `basic.bin`（約7.9KB）を cc65 で組み立てる。
  msbasic のソースツリー自体はこのリポジトリに
  入れない（取得手順はスクリプトのコメント参照）
- `doc/design.md` — 設計メモと実装記録（メモリマップ、
  モニタコール番地、検証結果）

## 検証の実績

- Klaus Dormann の 6502 テスト3種（functional /
  decimal / interrupt）が全通過
- KosabaOS の test.sh シナリオ AW（BASIC 対話）と
  AX（LOAD/SAVE の /sd 往復）が PASS

## 移植について

コアは OS を知らない形に切ってあり、移植層（コンソール
入出力とファイル読み書き）だけを差し替えて他の環境へ
持っていく遊び方ができる。最初の移植先が KosabaOS、
検証用にホスト移植がある。

## ライセンスの前提

GPL は使わない。BASIC は mist64/msbasic（BSD 系、
cc65 でビルド）、コアは自作。
