/* tako.c -- 6502 エミュレータ (doc/6502-design.md)
 *
 *   run tako <romfile> [load16進] [entry16進]
 *
 * KosabaOS のユーザープログラムとして動き、その上で
 * Microsoft BASIC (mist64/msbasic の KosabaOS ターゲット)
 * を対話させるのが目的。IwaC の C サブセットで書き、
 * 同じソースをホスト gcc でもコンパイルできる形に保つ
 * (TAKO_HOST を定義すると移植層が stdio に替わる。
 * 検証の順序: ホストで CPU を固めてから KosabaOS へ)。
 *
 * 舞台の約束 (KosabaOS): 出力は組み込み putc、入力と
 * ファイルは組み込み syscall3。新 syscall はなし。
 * ファイルスコープにはバイト単位でしか触らない char
 * 配列だけを置き、CPU 状態は main のローカル配列 st[]
 * に集めてポインタで渡す (nami の作法。nori の配置ずれで
 * スカラのグローバルが misaligned になる前例のため)。
 *
 * 機械の形:
 *   RAM/ROM の区別なしの 64KB 一枚 (g_mem)。ROM は
 *   load アドレスへ読み込むだけ (書き込みも素通し。
 *   BASIC は ROM 領域へ書かない前提の割り切り)
 *   モニタコール (msbasic OSI 系の番地をそのまま使う):
 *     $FFEB MONRDKEY  1文字入力 (印字可能文字はトラップ側が
 *                     エコーする。下記の「エコーの契約」参照)
 *     $FFEE MONCOUT   1文字出力
 *     $FFF1 MONISCNTC Ctrl-C 判定 (C=1 かつ A=3 で「押された」)
 *     $FFF4 LOAD      ファイルからプログラムを読み込む
 *     $FFF7 SAVE      プログラムをファイルへ保存する
 *   LOAD/SAVE のファイル名は、キーワードの後ろに続く
 *   "名前" を TXTPTR (ZP $C3 のセル、BASIC の CHRGET が
 *   持つ自己書き換えポインタ。kosaba.lbl で CHRGET=$00BC
 *   +7 と実測) から拾う。省略時は PROG.BAS。保存範囲は
 *   TXTTAB ($79) から VARTAB ($7B) の手前まで (リンクは
 *   絶対番地だが TXTTAB が固定なのでそのまま戻せる)。
 *   LOAD 後は VARTAB/ARYTAB ($7D)/STREND ($7F) を読み
 *   込み終端に合わせる。名前は FAT の 8.3 に合わせ、
 *   最後の '/' より後ろだけ大文字化する
 *   エコーの契約: msbasic の INLIN は受けた文字を格納
 *   するだけで印字可能文字をエコーせず (L2420 の OUTDO
 *   は rubout と '@' 専用)、INPUT 文も MONRDKEY を直接
 *   呼ぶだけ。つまり契約は「MONRDKEY 側がエコーする」
 *   (当時のモニタ ROM の流儀) で、RDKEY トラップが
 *   印字可能文字 ($20-$7E) をエコーしてから返す。CR は
 *   エコーしない: INLIN が CR を受けると CRDO で CRLF
 *   を MONCOUT へ出すため、二重に出すと空行が増える
 *   (2026-12-05、出力バイト列で実測して確定)。制御文字
 *   (Ctrl-C 等) と ESC (終了キー) もエコーしない
 *   改行の契約: msbasic の CRDO は改行を CRLF_1=CR と
 *   CRLF_2=LF の 2 回の MONCOUT 呼び出しで送る。一方
 *   tako の MONCOUT は CR を受けたら端末向けに CRLF を
 *   出す (CR 単独でも 1 改行になるように)。このままだと
 *   CRDO のたびに CRLF+LF になり、端末で空行になる
 *   (2026-12-06、実バイト列 \r\n\n で実測)。そこで
 *   MONCOUT は「直前に CR を出した」こと (R_CRPEND) を
 *   覚え、続く LF を 1 回だけ畳む。CRDO を 2 回続ける
 *   意図的な空行は CRLF が 2 回出てそのまま残る
 *   BS/DEL の演出: BASIC 本体には消去文字 '_' ($5F) を
 *   渡して INLIN にバッファの 1 文字を消させ、端末へは
 *   トラップ側 (入力文脈) から BS・空白・BS を出して
 *   実際に消えて見えるようにする。COUT 側では '_' を
 *   一切翻訳しないので PRINT "_" は化けない。行の長さは
 *   R_LINEPOS で数え、空行での BS では演出を出さない
 *   PC がモニタ番地に来たらエミュレータが横取りして
 *   ネイティブで処理し、RTS 相当で戻る (設計メモ案A)
 *   命令精度のみ (サイクル数えなし)。JMP indirect の
 *   ページ境界バグと ADC/SBC の decimal モードは再現する
 *
 * ホスト検証用の例外: TAKO_NOPROT を定義してビルドすると
 * ROM 書き込み保護が外れる (全 RAM の機械として動く)。
 * Klaus Dormann の functional test のような「64KB の
 * イメージを RAM に載せて走る」テストをホストで回す
 * ためのもので、KosabaOS 向けビルドでは定義しない。
 */

#ifdef TAKO_HOST
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/select.h>
typedef int int32;
typedef long long int64;
#endif

#define SYS_GETC 2
#define SYS_OPEN 4
#define SYS_READ 5
#define SYS_CLOSE 6
#define SYS_CREATE 9
#define SYS_WRITE 10

/* msbasic (kosaba ターゲット) のゼロページのセル。
 * いずれも kosaba.lbl と実測で確認した値 (doc 参照) */
#define ZP_TXTTAB 0x79
#define ZP_VARTAB 0x7B
#define ZP_ARYTAB 0x7D
#define ZP_STREND 0x7F
#define ZP_TXTPTR 0xC3

#define MON_RDKEY 0xFFEB
#define MON_COUT 0xFFEE
#define MON_ISCNTC 0xFFF1
#define MON_LOAD 0xFFF4
#define MON_SAVE 0xFFF7

/* st[] の添え字 (CPU 状態と入出力の持ち回り) */
#define R_A 0
#define R_X 1
#define R_Y 2
#define R_SP 3
#define R_PC 4
#define R_P 5
#define R_HALT 6
#define R_INBUF 7
#define R_STEPS 8
#define R_LINEPOS 11
#define R_CRPEND 12

/* フラグ (P レジスタのビット) */
#define F_C 1
#define F_Z 2
#define F_I 4
#define F_D 8
#define F_B 16
#define F_U 32
#define F_V 64
#define F_N 128

char g_mem[65536];

/* ROM 領域の範囲 (バイト単位でしか触らないので char 配列):
 * [0..1] = 開始アドレス (LE)、[2..3] = 終端アドレス (LE)。
 * 書き込みはこの範囲を無視する (実機の ROM と同じ振る舞い。
 * msbasic の RAM サイズ探査が ROM 先頭で止まるためにも
 * 必要)。main が port_load の結果から設定する */
char g_cfg[4];

/* LOAD/SAVE のファイル名バッファ (バイト単位でしか
 * 触らないので char 配列でよい) */
char g_fname[48];

#ifdef TAKO_HOST
/* Dormann interrupt test 用のフィードバックレジスタ
 * ($BFFC) の状態。ホスト専用ハーネスの持ち物で、
 * KosabaOS 向けビルドには入らない。bit0 = IRQ (レベル)、
 * bit1 = NMI (立ち上がり)、bit7 = diag stop */
int g_fb_val;
int g_fb_nmi_pend;
int g_fb_nmi_last;
int g_fb_diag;
#endif

int32 cfg16(int32 idx)
{
    return (g_cfg[idx] & 255) | ((g_cfg[idx + 1] & 255) << 8);
}

void cfg16_set(int32 idx, int32 v)
{
    g_cfg[idx] = (char)(v & 255);
    g_cfg[idx + 1] = (char)((v >> 8) & 255);
}

/* ---- 移植層: 出力 ------------------------------------ */

void port_putc(int32 c)
{
#ifdef TAKO_HOST
    putchar(c);
    fflush(stdout);
#else
    putc(c);
#endif
}

void out_str(char *s)
{
    while (*s != 0) {
        port_putc(*s & 255);
        s = s + 1;
    }
}

void out_hex(int32 v, int32 digits)
{
    int32 shift;
    int32 d;
    shift = (digits - 1) * 4;
    while (shift >= 0) {
        d = (v >> shift) & 15;
        if (d < 10) {
            port_putc(48 + d);
        } else {
            port_putc(55 + d);
        }
        shift = shift - 4;
    }
}

/* ---- 移植層: 入力 --------------------------------------
 * R_INBUF は「1文字先読みバッファ + 1」(0 = 空)。
 * ISCNTC の覗き見で読んだ文字を RDKEY が受け直すために
 * 使う。port_pollc は待たずに 1 文字を覗き、あれば
 * R_INBUF に残してその値を返し、無ければ -1 を返す */

int32 port_getc_block(int32 *st)
{
    int32 c;
    if (st[R_INBUF] != 0) {
        c = st[R_INBUF] - 1;
        st[R_INBUF] = 0;
        return c;
    }
#ifdef TAKO_HOST
    c = getchar();
    if (c < 0) {
        st[R_HALT] = 2;
        return 13;
    }
    return c;
#else
    c = -1;
    while (c < 0) {
        c = (int32)syscall3(SYS_GETC, 0, 0, 0);
    }
    return c & 255;
#endif
}

int32 port_pollc(int32 *st)
{
    int32 c;
    if (st[R_INBUF] != 0) {
        return st[R_INBUF] - 1;
    }
#ifdef TAKO_HOST
    {
        fd_set rf;
        struct timeval tv;
        int32 r;
        FD_ZERO(&rf);
        FD_SET(0, &rf);
        tv.tv_sec = 0;
        tv.tv_usec = 0;
        r = select(1, &rf, NULL, NULL, &tv);
        if (r <= 0) {
            return -1;
        }
        c = getchar();
        if (c < 0) {
            return -1;
        }
    }
#else
    c = (int32)syscall3(SYS_GETC, 0, 1, 0);
    if (c < 0) {
        return -1;
    }
    c = c & 255;
#endif
    st[R_INBUF] = c + 1;
    return c;
}

/* ---- 移植層: ROM ファイル読み --------------------------
 * path の内容を g_mem の addr から先へ読み、読んだ
 * バイト数を返す。開けなければ -1 */

int32 port_load(int32 *st, char *path, int32 addr)
{
    int32 total;
    total = 0;
#ifdef TAKO_HOST
    {
        FILE *f;
        int32 c;
        f = fopen(path, "rb");
        if (f == NULL) {
            return -1;
        }
        c = fgetc(f);
        while (c >= 0) {
            if (addr + total < 65536) {
                g_mem[addr + total] = (char)c;
            }
            total = total + 1;
            c = fgetc(f);
        }
        fclose(f);
    }
#else
    {
        int32 fd;
        int32 r;
        fd = (int32)syscall3(SYS_OPEN, path, 0, 0);
        if (fd < 0) {
            return -1;
        }
        r = 1;
        while (r > 0) {
            if (addr + total >= 65536) {
                break;
            }
            r = (int32)syscall3(SYS_READ, fd,
                                g_mem + addr + total, 4096);
            if (r > 0) {
                total = total + r;
            }
        }
        syscall3(SYS_CLOSE, fd, 0, 0);
    }
#endif
    return total;
}

/* ---- 移植層: ファイル保存 (LOAD/SAVE 用) ---------------
 * g_mem の addr から len バイトを path へ書く。成功で 0、
 * 失敗で -1。port_load と対の作り */

int32 port_save_file(char *path, int32 addr, int32 len)
{
#ifdef TAKO_HOST
    {
        FILE *f;
        int32 i;
        f = fopen(path, "wb");
        if (f == NULL) {
            return -1;
        }
        i = 0;
        while (i < len) {
            fputc(g_mem[addr + i] & 255, f);
            i = i + 1;
        }
        fclose(f);
    }
#else
    {
        int32 fd;
        int32 done;
        int32 w;
        fd = (int32)syscall3(SYS_CREATE, path, 0, 0);
        if (fd < 0) {
            return -1;
        }
        done = 0;
        while (done < len) {
            w = (int32)syscall3(SYS_WRITE, fd,
                                g_mem + addr + done, len - done);
            if (w <= 0) {
                syscall3(SYS_CLOSE, fd, 0, 0);
                return -1;
            }
            done = done + w;
        }
        syscall3(SYS_CLOSE, fd, 0, 0);
    }
#endif
    return 0;
}

/* path の内容を g_mem の addr から先へ読み、読んだ
 * バイト数を返す (上限 max)。開けなければ -1。
 * ROM 読み込みの port_load と違い、こちらは上限を
 * 呼び出し側 (LOAD) が決める */
int32 port_load_file(char *path, int32 addr, int32 max)
{
    int32 total;
    total = 0;
#ifdef TAKO_HOST
    {
        FILE *f;
        int32 c;
        f = fopen(path, "rb");
        if (f == NULL) {
            return -1;
        }
        c = fgetc(f);
        while (c >= 0 && total < max) {
            g_mem[addr + total] = (char)c;
            total = total + 1;
            c = fgetc(f);
        }
        fclose(f);
    }
#else
    {
        int32 fd;
        int32 r;
        fd = (int32)syscall3(SYS_OPEN, path, 0, 0);
        if (fd < 0) {
            return -1;
        }
        r = 1;
        while (r > 0 && total < max) {
            r = (int32)syscall3(SYS_READ, fd,
                                g_mem + addr + total, 4096);
            if (r > 0) {
                total = total + r;
            }
        }
        syscall3(SYS_CLOSE, fd, 0, 0);
    }
#endif
    return total;
}

/* ---- メモリとスタック -------------------------------- */

int32 rd(int32 addr)
{
    addr = addr & 65535;
#ifdef TAKO_HOST
    if (addr == 0xBFFC) {
        return g_fb_val;
    }
#endif
    return g_mem[addr] & 255;
}

void wr(int32 addr, int32 v)
{
    addr = addr & 65535;
#ifdef TAKO_HOST
    if (addr == 0xBFFC) {
        int32 nmi;
        g_fb_val = v & 255;
        if (v & 128) {
            g_fb_diag = 1;
        }
        nmi = (v >> 1) & 1;
        if (nmi == 1 && g_fb_nmi_last == 0) {
            g_fb_nmi_pend = 1;
        }
        g_fb_nmi_last = nmi;
    }
#endif
#ifndef TAKO_NOPROT
    if (addr >= cfg16(0) && addr < cfg16(2)) {
        return;
    }
#endif
    g_mem[addr] = (char)(v & 255);
}

int32 rd16(int32 addr)
{
    return rd(addr) | (rd(addr + 1) << 8);
}

void push(int32 *st, int32 v)
{
    wr(256 + st[R_SP], v);
    st[R_SP] = (st[R_SP] - 1) & 255;
}

int32 pop(int32 *st)
{
    st[R_SP] = (st[R_SP] + 1) & 255;
    return rd(256 + st[R_SP]);
}

void set_nz(int32 *st, int32 v)
{
    v = v & 255;
    st[R_P] = st[R_P] & ~(F_N | F_Z);
    if (v == 0) {
        st[R_P] = st[R_P] | F_Z;
    }
    if (v & 128) {
        st[R_P] = st[R_P] | F_N;
    }
}

int32 fetch(int32 *st)
{
    int32 v;
    v = rd(st[R_PC]);
    st[R_PC] = (st[R_PC] + 1) & 65535;
    return v;
}

int32 fetch16(int32 *st)
{
    int32 lo;
    lo = fetch(st);
    return lo | (fetch(st) << 8);
}

/* ---- アドレッシングモード (実効アドレスを返す) -------- */

int32 ea_zp(int32 *st)
{
    return fetch(st);
}

int32 ea_zpx(int32 *st)
{
    return (fetch(st) + st[R_X]) & 255;
}

int32 ea_zpy(int32 *st)
{
    return (fetch(st) + st[R_Y]) & 255;
}

int32 ea_abs(int32 *st)
{
    return fetch16(st);
}

int32 ea_abx(int32 *st)
{
    return (fetch16(st) + st[R_X]) & 65535;
}

int32 ea_aby(int32 *st)
{
    return (fetch16(st) + st[R_Y]) & 65535;
}

int32 ea_izx(int32 *st)
{
    int32 zp;
    zp = (fetch(st) + st[R_X]) & 255;
    return rd(zp) | (rd((zp + 1) & 255) << 8);
}

int32 ea_izy(int32 *st)
{
    int32 zp;
    zp = fetch(st);
    return (rd(zp) | (rd((zp + 1) & 255) << 8)) + st[R_Y];
}

/* ---- 演算 (値を受け取る形) ---------------------------- */

void op_adc(int32 *st, int32 v)
{
    int32 a;
    int32 c;
    int32 r;
    a = st[R_A];
    c = 0;
    if (st[R_P] & F_C) {
        c = 1;
    }
    r = a + v + c;
    st[R_P] = st[R_P] & ~(F_C | F_V);
    if (r > 255) {
        st[R_P] = st[R_P] | F_C;
    }
    if ((~(a ^ v) & (a ^ r)) & 128) {
        st[R_P] = st[R_P] | F_V;
    }
    if (st[R_P] & F_D) {
        /* decimal: N/V/Z はバイナリ結果のまま (NMOS の
         * 振る舞い)、A と C だけ BCD 補正する */
        int32 lo;
        int32 hi;
        lo = (a & 15) + (v & 15) + c;
        if (lo > 9) {
            lo = lo + 6;
        }
        hi = ((a >> 4) & 15) + ((v >> 4) & 15);
        if (lo > 15) {
            hi = hi + 1;
        }
        st[R_P] = st[R_P] & ~F_C;
        if (hi > 9) {
            hi = hi + 6;
            st[R_P] = st[R_P] | F_C;
        }
        st[R_A] = ((hi & 15) << 4) | (lo & 15);
        set_nz(st, r);
        return;
    }
    st[R_A] = r & 255;
    set_nz(st, st[R_A]);
}

void op_sbc(int32 *st, int32 v)
{
    int32 a;
    int32 c;
    int32 r;
    a = st[R_A];
    c = 1;
    if ((st[R_P] & F_C) == 0) {
        c = 0;
    }
    r = a - v - (1 - c);
    st[R_P] = st[R_P] & ~(F_C | F_V);
    if (r >= 0) {
        st[R_P] = st[R_P] | F_C;
    }
    if (((a ^ v) & (a ^ r)) & 128) {
        st[R_P] = st[R_P] | F_V;
    }
    st[R_A] = r & 255;
    set_nz(st, st[R_A]);
    if (st[R_P] & F_D) {
        /* decimal: フラグはバイナリ結果のまま、A だけ
         * BCD 補正する */
        int32 lo;
        int32 hi;
        lo = (a & 15) - (v & 15) - (1 - c);
        hi = ((a >> 4) & 15) - ((v >> 4) & 15);
        if (lo < 0) {
            lo = lo - 6;
            hi = hi - 1;
        }
        if (hi < 0) {
            hi = hi - 6;
        }
        st[R_A] = ((hi & 15) << 4) | (lo & 15);
    }
}

void op_cmp(int32 *st, int32 reg, int32 v)
{
    int32 r;
    r = (reg - v) & 255;
    st[R_P] = st[R_P] & ~F_C;
    if (reg >= v) {
        st[R_P] = st[R_P] | F_C;
    }
    set_nz(st, r);
}

void op_bit(int32 *st, int32 v)
{
    st[R_P] = st[R_P] & ~(F_N | F_V | F_Z);
    if (v & 128) {
        st[R_P] = st[R_P] | F_N;
    }
    if (v & 64) {
        st[R_P] = st[R_P] | F_V;
    }
    if ((st[R_A] & v) == 0) {
        st[R_P] = st[R_P] | F_Z;
    }
}

/* シフト/ローテート: 値を取り、結果を返しつつ C を更新 */
int32 op_asl_v(int32 *st, int32 v)
{
    st[R_P] = st[R_P] & ~F_C;
    if (v & 128) {
        st[R_P] = st[R_P] | F_C;
    }
    v = (v << 1) & 255;
    set_nz(st, v);
    return v;
}

int32 op_lsr_v(int32 *st, int32 v)
{
    st[R_P] = st[R_P] & ~F_C;
    if (v & 1) {
        st[R_P] = st[R_P] | F_C;
    }
    v = (v >> 1) & 255;
    set_nz(st, v);
    return v;
}

int32 op_rol_v(int32 *st, int32 v)
{
    int32 c;
    c = 0;
    if (st[R_P] & F_C) {
        c = 1;
    }
    st[R_P] = st[R_P] & ~F_C;
    if (v & 128) {
        st[R_P] = st[R_P] | F_C;
    }
    v = ((v << 1) | c) & 255;
    set_nz(st, v);
    return v;
}

int32 op_ror_v(int32 *st, int32 v)
{
    int32 c;
    c = 0;
    if (st[R_P] & F_C) {
        c = 128;
    }
    st[R_P] = st[R_P] & ~F_C;
    if (v & 1) {
        st[R_P] = st[R_P] | F_C;
    }
    v = ((v >> 1) | c) & 255;
    set_nz(st, v);
    return v;
}

void do_branch(int32 *st, int32 cond)
{
    int32 off;
    off = fetch(st);
    if (cond) {
        if (off & 128) {
            off = off - 256;
        }
        st[R_PC] = (st[R_PC] + off) & 65535;
    }
}

/* RTS 相当: スタックから戻り番地を引いて +1 */
void do_rts(int32 *st)
{
    int32 lo;
    lo = pop(st);
    st[R_PC] = ((pop(st) << 8) | lo) + 1;
    st[R_PC] = st[R_PC] & 65535;
}

void out_dec(int32 v)
{
    char buf[8];
    int32 i;
    i = 0;
    if (v == 0) {
        port_putc(48);
        return;
    }
    while (v > 0) {
        buf[i] = (char)(48 + (v % 10));
        i = i + 1;
        v = v / 10;
    }
    while (i > 0) {
        i = i - 1;
        port_putc(buf[i] & 255);
    }
}

int32 zp16(int32 cell)
{
    return rd(cell) | (rd(cell + 1) << 8);
}

void zp16_set(int32 cell, int32 v)
{
    wr(cell, v & 255);
    wr(cell + 1, (v >> 8) & 255);
}

/* LOAD/SAVE のファイル名を決める。キーワードの直後に
 * "名前" があれば TXTPTR から拾い、TXTPTR を閉じ引用符の
 * 次へ進める (進めないと NEWSTT が引用符を見て ?SN ERROR
 * になる。実測で確認)。無ければ PROG.BAS。名前のうち
 * 最後の '/' より後ろは大文字化する (FAT の 8.3 対策で、
 * /sd のようなディレクトリ部は打たれたまま残す) */
void mon_parse_name(int32 *st)
{
    int32 tp;
    int32 i;
    int32 c;
    int32 base;
    char *defname;
    tp = zp16(ZP_TXTPTR);
    if (rd(tp) != 34) {
        defname = "PROG.BAS";
        i = 0;
        while (defname[i] != 0) {
            g_fname[i] = defname[i];
            i = i + 1;
        }
        g_fname[i] = 0;
        return;
    }
    tp = tp + 1;
    i = 0;
    base = 0;
    while (1) {
        c = rd(tp);
        if (c == 34) {
            tp = tp + 1;
            break;
        }
        if (c == 0) {
            break;
        }
        if (i < 40) {
            g_fname[i] = (char)c;
            if (c == 47) {
                base = i + 1;
            }
            i = i + 1;
        }
        tp = tp + 1;
    }
    g_fname[i] = 0;
    zp16_set(ZP_TXTPTR, tp);
    i = base;
    while (g_fname[i] != 0) {
        c = g_fname[i] & 255;
        if (c >= 97 && c <= 122) {
            g_fname[i] = (char)(c - 32);
        }
        i = i + 1;
    }
}

/* ---- モニタコールの横取り ------------------------------
 * PC がモニタ番地にいたら 1 回分を処理して RTS 相当で
 * 戻る。対象でなければ 0 を返す */

int32 mon_trap(int32 *st)
{
    int32 pc;
    int32 c;
    pc = st[R_PC];
    if (pc == MON_COUT) {
        c = st[R_A];
        if (c == 10) {
            /* LF: 直前に CR を出していたら、その CR で
             * 既に CRLF を出しているので、この LF は
             * 畳む (CRDO の CRLF_2 対策。改行の契約は
             * ヘッダ参照)。素の LF 単独はそのまま出す */
            if (st[R_CRPEND]) {
                st[R_CRPEND] = 0;
            } else {
                port_putc(c);
            }
        } else if (c == 13) {
            /* CR: 端末向けには CRLF として出し、続く
             * LF を畳めるよう印を立てる。CR が続く場合
             * (意図的な空行) はその都度 CRLF が出る */
            port_putc(13);
            port_putc(10);
            st[R_CRPEND] = 1;
        } else {
            /* CR でも LF でもない文字が来たら印は消す
             * (文字列中の CR の直後が LF でない場合に、
             * 離れた場所の LF を誤って畳まないため) */
            st[R_CRPEND] = 0;
            port_putc(c);
        }
        do_rts(st);
        return 1;
    }
    if (pc == MON_RDKEY) {
        c = port_getc_block(st);
        if (c == 27) {
            /* ESC は tako 自体の終了キー (BASIC には渡さない。
             * 対話から Nish へ戻るための v1 の割り切り) */
            st[R_HALT] = 4;
            return 1;
        }
        if (c == 10) {
            c = 13;
        }
        if (c == 8 || c == 127) {
            /* 消去: BASIC 本来の消去文字 '_' ($5F) へ
             * 翻訳して渡し、INLIN の L2420 にバッファの
             * 1 文字を消させる。端末表示の演出 (BS・
             * 空白・BS) は入力文脈であるここから出す。
             * COUT 側では '_' を翻訳しないので、PRINT
             * の '_' は化けない。行が空 (R_LINEPOS=0)
             * のときは演出を出さない (プロンプトを
             * 消してしまうため)。なお kosaba ターゲット
             * では OSI が未定義で、L2420 の OUTDO は
             * コンパイルされない (OSI のときだけ有効)
             * ので、演出が二重になることはない */
            if (st[R_LINEPOS] > 0) {
                port_putc(8);
                port_putc(32);
                port_putc(8);
                st[R_LINEPOS] = st[R_LINEPOS] - 1;
            }
            c = 95;
        } else if (c == 13) {
            /* CR はエコーしない。INLIN が CR を受けると
             * L29B9 → CRDO が CRLF を MONCOUT へ出すので、
             * ここでも出すと Enter のたびに空行が増える */
            st[R_LINEPOS] = 0;
        } else if (c == 64) {
            /* '@' は印字可能文字としてエコーする。
             * 行全体の取り消しは INLIN (L2423) の仕事で、
             * 取り消し後の改行も CRDO が出す */
            port_putc(c);
            st[R_LINEPOS] = 0;
        } else if (c >= 32 && c <= 126) {
            /* 印字可能文字のエコー (契約はヘッダ参照)。
             * INLIN の行入力でも INPUT / GET でも、入力は
             * すべてこの RDKEY を通るので一様に効く */
            port_putc(c);
            st[R_LINEPOS] = st[R_LINEPOS] + 1;
        }
        /* 制御文字 (Ctrl-C = 3 等) はエコーしない。端末に
         * 出しても見えないバイトで、INLIN も $20 未満を
         * 捨てる契約。Ctrl-C の検出は ISCNTC 側の仕事 */
        st[R_A] = c;
        do_rts(st);
        return 1;
    }
    if (pc == MON_ISCNTC) {
        c = port_pollc(st);
        st[R_P] = st[R_P] & ~F_C;
        if (c == 3) {
            st[R_INBUF] = 0;
            st[R_A] = 3;
            st[R_P] = st[R_P] | F_C;
        } else {
            st[R_A] = 0;
        }
        do_rts(st);
        return 1;
    }
    if (pc == MON_SAVE) {
        int32 start;
        int32 len;
        mon_parse_name(st);
        start = zp16(ZP_TXTTAB);
        len = zp16(ZP_VARTAB) - start;
        if (len < 0) {
            len = 0;
        }
        if (port_save_file(g_fname, start, len) == 0) {
            out_str("tako: saved ");
            out_str(g_fname);
            out_str(" (");
            out_dec(len);
            out_str(" bytes)\n");
        } else {
            out_str("tako: SAVE failed: ");
            out_str(g_fname);
            out_str("\n");
        }
        do_rts(st);
        return 1;
    }
    if (pc == MON_LOAD) {
        int32 start;
        int32 n;
        int32 max;
        mon_parse_name(st);
        start = zp16(ZP_TXTTAB);
        max = cfg16(0) - start;
        if (max < 0) {
            max = 0;
        }
        n = port_load_file(g_fname, start, max);
        if (n < 0) {
            out_str("tako: LOAD failed: ");
            out_str(g_fname);
            out_str("\n");
        } else {
            zp16_set(ZP_VARTAB, start + n);
            zp16_set(ZP_ARYTAB, start + n);
            zp16_set(ZP_STREND, start + n);
            out_str("tako: loaded ");
            out_str(g_fname);
            out_str(" (");
            out_dec(n);
            out_str(" bytes)\n");
        }
        do_rts(st);
        return 1;
    }
    return 0;
}

/* ---- 命令実行 ------------------------------------------------
 * 公式 opcode を (op & 3) の 3 グループに分ける古典的な
 * デコードで処理する。グループ 01 は 8 命令 × 8 モードの
 * 規則配置 (ORA/AND/EOR/ADC/STA/LDA/CMP/SBC)、グループ 10 は
 * シフト・LDX/STX・INC/DEC、グループ 00 は BIT/JMP/STY/LDY/
 * CPX/CPY。単発命令 (BRK/JSR/分岐/スタック/転送など) は
 * グループ判定の前に個別に拾う。拾えなかった opcode は
 * 未定義として停止する (R_HALT=1、R_BADOP/R_BADPC に記録) */

#define R_BADOP 9
#define R_BADPC 10

int32 step_group1(int32 *st, int32 op)
{
    int32 aaa;
    int32 bbb;
    int32 ea;
    int32 v;
    aaa = (op >> 5) & 7;
    bbb = (op >> 2) & 7;
    ea = 0;
    v = 0;
    if (bbb == 2) {
        if (aaa == 4) {
            return 0;
        }
        v = fetch(st);
    } else {
        if (bbb == 0) {
            ea = ea_izx(st);
        } else if (bbb == 1) {
            ea = ea_zp(st);
        } else if (bbb == 3) {
            ea = ea_abs(st);
        } else if (bbb == 4) {
            ea = ea_izy(st);
        } else if (bbb == 5) {
            ea = ea_zpx(st);
        } else if (bbb == 6) {
            ea = ea_aby(st);
        } else {
            ea = ea_abx(st);
        }
        v = rd(ea);
    }
    if (aaa == 0) {
        st[R_A] = st[R_A] | v;
        set_nz(st, st[R_A]);
    } else if (aaa == 1) {
        st[R_A] = st[R_A] & v;
        set_nz(st, st[R_A]);
    } else if (aaa == 2) {
        st[R_A] = st[R_A] ^ v;
        set_nz(st, st[R_A]);
    } else if (aaa == 3) {
        op_adc(st, v);
    } else if (aaa == 4) {
        wr(ea, st[R_A]);
    } else if (aaa == 5) {
        st[R_A] = v;
        set_nz(st, v);
    } else if (aaa == 6) {
        op_cmp(st, st[R_A], v);
    } else {
        op_sbc(st, v);
    }
    return 1;
}

int32 step_group2(int32 *st, int32 op)
{
    int32 aaa;
    int32 bbb;
    int32 ea;
    int32 v;
    aaa = (op >> 5) & 7;
    bbb = (op >> 2) & 7;
    ea = 0;
    if (aaa <= 3) {
        /* ASL / ROL / LSR / ROR */
        if (bbb == 2) {
            v = st[R_A];
            if (aaa == 0) {
                v = op_asl_v(st, v);
            } else if (aaa == 1) {
                v = op_rol_v(st, v);
            } else if (aaa == 2) {
                v = op_lsr_v(st, v);
            } else {
                v = op_ror_v(st, v);
            }
            st[R_A] = v;
            return 1;
        }
        if (bbb == 1) {
            ea = ea_zp(st);
        } else if (bbb == 3) {
            ea = ea_abs(st);
        } else if (bbb == 5) {
            ea = ea_zpx(st);
        } else if (bbb == 7) {
            ea = ea_abx(st);
        } else {
            return 0;
        }
        v = rd(ea);
        if (aaa == 0) {
            v = op_asl_v(st, v);
        } else if (aaa == 1) {
            v = op_rol_v(st, v);
        } else if (aaa == 2) {
            v = op_lsr_v(st, v);
        } else {
            v = op_ror_v(st, v);
        }
        wr(ea, v);
        return 1;
    }
    if (aaa == 4) {
        /* STX: zpy インデクスに注意 */
        if (bbb == 1) {
            ea = ea_zp(st);
        } else if (bbb == 5) {
            ea = ea_zpy(st);
        } else if (bbb == 3) {
            ea = ea_abs(st);
        } else {
            return 0;
        }
        wr(ea, st[R_X]);
        return 1;
    }
    if (aaa == 5) {
        /* LDX: abs インデクスは Y */
        if (bbb == 0) {
            st[R_X] = fetch(st);
            set_nz(st, st[R_X]);
            return 1;
        }
        if (bbb == 1) {
            ea = ea_zp(st);
        } else if (bbb == 5) {
            ea = ea_zpy(st);
        } else if (bbb == 3) {
            ea = ea_abs(st);
        } else if (bbb == 7) {
            ea = ea_aby(st);
        } else {
            return 0;
        }
        st[R_X] = rd(ea);
        set_nz(st, st[R_X]);
        return 1;
    }
    /* INC (aaa=7) / DEC (aaa=6) */
    if (bbb == 1) {
        ea = ea_zp(st);
    } else if (bbb == 3) {
        ea = ea_abs(st);
    } else if (bbb == 5) {
        ea = ea_zpx(st);
    } else if (bbb == 7) {
        ea = ea_abx(st);
    } else {
        return 0;
    }
    v = rd(ea);
    if (aaa == 7) {
        v = (v + 1) & 255;
    } else {
        v = (v - 1) & 255;
    }
    wr(ea, v);
    set_nz(st, v);
    return 1;
}

int32 step_group0(int32 *st, int32 op)
{
    int32 aaa;
    int32 bbb;
    int32 ea;
    aaa = (op >> 5) & 7;
    bbb = (op >> 2) & 7;
    ea = 0;
    if (aaa == 1) {
        /* BIT */
        if (bbb == 1) {
            ea = ea_zp(st);
        } else if (bbb == 3) {
            ea = ea_abs(st);
        } else {
            return 0;
        }
        op_bit(st, rd(ea));
        return 1;
    }
    if (aaa == 2) {
        /* JMP abs */
        if (bbb != 3) {
            return 0;
        }
        ea = ea_abs(st);
        if (ea == (st[R_PC] - 3)) {
            st[R_HALT] = 3;
        }
        st[R_PC] = ea;
        return 1;
    }
    if (aaa == 3) {
        /* JMP ind: ページ境界バグを再現する */
        if (bbb != 3) {
            return 0;
        }
        ea = ea_abs(st);
        st[R_PC] = rd(ea) |
            (rd((ea & 65280) | ((ea + 1) & 255)) << 8);
        return 1;
    }
    if (aaa == 4) {
        /* STY */
        if (bbb == 1) {
            ea = ea_zp(st);
        } else if (bbb == 5) {
            ea = ea_zpx(st);
        } else if (bbb == 3) {
            ea = ea_abs(st);
        } else {
            return 0;
        }
        wr(ea, st[R_Y]);
        return 1;
    }
    if (aaa == 5) {
        /* LDY */
        if (bbb == 0) {
            st[R_Y] = fetch(st);
        } else {
            if (bbb == 1) {
                ea = ea_zp(st);
            } else if (bbb == 3) {
                ea = ea_abs(st);
            } else if (bbb == 5) {
                ea = ea_zpx(st);
            } else if (bbb == 7) {
                ea = ea_abx(st);
            } else {
                return 0;
            }
            st[R_Y] = rd(ea);
        }
        set_nz(st, st[R_Y]);
        return 1;
    }
    if (aaa == 6 || aaa == 7) {
        /* CPY (6) / CPX (7) */
        if (bbb == 0) {
            ea = fetch(st);
        } else if (bbb == 1) {
            ea = rd(ea_zp(st));
        } else if (bbb == 3) {
            ea = rd(ea_abs(st));
        } else {
            return 0;
        }
        if (aaa == 6) {
            op_cmp(st, st[R_Y], ea);
        } else {
            op_cmp(st, st[R_X], ea);
        }
        return 1;
    }
    return 0;
}

int32 step(int32 *st)
{
    int32 op;
    int32 pc0;
    int32 v;
    pc0 = st[R_PC];
    op = fetch(st);
    st[R_STEPS] = st[R_STEPS] + 1;

    /* 単発命令 (グループ判定より先に拾う) */
    if (op == 0x00) {
        /* BRK: 署名バイトを 1 つ飛ばして割り込みへ */
        st[R_PC] = (st[R_PC] + 1) & 65535;
        push(st, (st[R_PC] >> 8) & 255);
        push(st, st[R_PC] & 255);
        push(st, st[R_P] | F_B | F_U);
        st[R_P] = st[R_P] | F_I;
        st[R_PC] = rd16(65534);
        return 1;
    }
    if (op == 0x20) {
        /* JSR */
        v = fetch16(st);
        st[R_PC] = (st[R_PC] - 1) & 65535;
        push(st, (st[R_PC] >> 8) & 255);
        push(st, st[R_PC] & 255);
        st[R_PC] = v;
        return 1;
    }
    if (op == 0x40) {
        /* RTI */
        st[R_P] = (pop(st) & ~F_B) | F_U;
        v = pop(st);
        st[R_PC] = (pop(st) << 8) | v;
        return 1;
    }
    if (op == 0x60) {
        do_rts(st);
        return 1;
    }
    if (op == 0x08) {
        push(st, st[R_P] | F_B | F_U);
        return 1;
    }
    if (op == 0x28) {
        st[R_P] = (pop(st) & ~F_B) | F_U;
        return 1;
    }
    if (op == 0x48) {
        push(st, st[R_A]);
        return 1;
    }
    if (op == 0x68) {
        st[R_A] = pop(st);
        set_nz(st, st[R_A]);
        return 1;
    }
    if ((op & 31) == 16) {
        /* 分岐: op のビット 5..7 が条件の種類 */
        v = (op >> 5) & 7;
        if (v == 0) {
            do_branch(st, (st[R_P] & F_N) == 0);
        } else if (v == 1) {
            do_branch(st, (st[R_P] & F_N) != 0);
        } else if (v == 2) {
            do_branch(st, (st[R_P] & F_V) == 0);
        } else if (v == 3) {
            do_branch(st, (st[R_P] & F_V) != 0);
        } else if (v == 4) {
            do_branch(st, (st[R_P] & F_C) == 0);
        } else if (v == 5) {
            do_branch(st, (st[R_P] & F_C) != 0);
        } else if (v == 6) {
            do_branch(st, (st[R_P] & F_Z) == 0);
        } else {
            do_branch(st, (st[R_P] & F_Z) != 0);
        }
        return 1;
    }
    if (op == 0x18) {
        st[R_P] = st[R_P] & ~F_C;
        return 1;
    }
    if (op == 0x38) {
        st[R_P] = st[R_P] | F_C;
        return 1;
    }
    if (op == 0x58) {
        st[R_P] = st[R_P] & ~F_I;
        return 1;
    }
    if (op == 0x78) {
        st[R_P] = st[R_P] | F_I;
        return 1;
    }
    if (op == 0xB8) {
        st[R_P] = st[R_P] & ~F_V;
        return 1;
    }
    if (op == 0xD8) {
        st[R_P] = st[R_P] & ~F_D;
        return 1;
    }
    if (op == 0xF8) {
        st[R_P] = st[R_P] | F_D;
        return 1;
    }
    if (op == 0xEA) {
        return 1;
    }
    if (op == 0xAA) {
        st[R_X] = st[R_A];
        set_nz(st, st[R_X]);
        return 1;
    }
    if (op == 0xA8) {
        st[R_Y] = st[R_A];
        set_nz(st, st[R_Y]);
        return 1;
    }
    if (op == 0x8A) {
        st[R_A] = st[R_X];
        set_nz(st, st[R_A]);
        return 1;
    }
    if (op == 0x98) {
        st[R_A] = st[R_Y];
        set_nz(st, st[R_A]);
        return 1;
    }
    if (op == 0xBA) {
        st[R_X] = st[R_SP];
        set_nz(st, st[R_X]);
        return 1;
    }
    if (op == 0x9A) {
        st[R_SP] = st[R_X];
        return 1;
    }
    if (op == 0xE8) {
        st[R_X] = (st[R_X] + 1) & 255;
        set_nz(st, st[R_X]);
        return 1;
    }
    if (op == 0xC8) {
        st[R_Y] = (st[R_Y] + 1) & 255;
        set_nz(st, st[R_Y]);
        return 1;
    }
    if (op == 0xCA) {
        st[R_X] = (st[R_X] - 1) & 255;
        set_nz(st, st[R_X]);
        return 1;
    }
    if (op == 0x88) {
        st[R_Y] = (st[R_Y] - 1) & 255;
        set_nz(st, st[R_Y]);
        return 1;
    }

    if ((op & 3) == 1) {
        if (step_group1(st, op)) {
            return 1;
        }
    } else if ((op & 3) == 2) {
        if (step_group2(st, op)) {
            return 1;
        }
    } else if ((op & 3) == 0) {
        if (step_group0(st, op)) {
            return 1;
        }
    }
    st[R_HALT] = 1;
    st[R_BADOP] = op;
    st[R_BADPC] = pc0;
    return 0;
}

/* ---- 引数の 16 進パース (不正なら -1) ------------------ */

int32 parse_hex(char *s)
{
    int32 v;
    int32 c;
    v = 0;
    if (*s == 0) {
        return -1;
    }
    while (*s != 0) {
        c = *s & 255;
        v = v << 4;
        if (c >= 48 && c <= 57) {
            v = v + (c - 48);
        } else if (c >= 65 && c <= 70) {
            v = v + (c - 55);
        } else if (c >= 97 && c <= 102) {
            v = v + (c - 87);
        } else {
            return -1;
        }
        s = s + 1;
    }
    return v & 65535;
}

int32 parse_dec(char *s)
{
    int32 v;
    int32 c;
    v = 0;
    if (*s == 0) {
        return -1;
    }
    while (*s != 0) {
        c = *s & 255;
        if (c < 48 || c > 57) {
            return -1;
        }
        v = v * 10 + (c - 48);
        s = s + 1;
    }
    return v;
}

#ifdef TAKO_HOST
/* 割り込み進入 (ホスト専用ハーネス)。NMOS の作法どおり
 * D は消さず、B=0 / U=1 で P を積み、I を立ててベクタへ。
 * BRK (B=1、PC+2) との違いは step の BRK 側にある */
void do_interrupt(int32 *st, int32 vec)
{
    push(st, (st[R_PC] >> 8) & 255);
    push(st, st[R_PC] & 255);
    push(st, (st[R_P] & ~F_B) | F_U);
    st[R_P] = st[R_P] | F_I;
    st[R_PC] = rd16(vec);
}
#endif

/* ---- 入口 ----------------------------------------------
 * tako <romfile> [load16進] [entry16進] [最大命令数10進]
 * 既定: load=$A000、entry=load と同じ、最大命令数=0 (無制限)
 * 終了ステータス: 0 = 正常停止 (自己ループ / 入力 EOF)、
 * 1 = ROM が読めない、2 = 引数不正、3 = 未定義 opcode */

int32 main(int32 argc, char **argv)
{
    int32 st[16];
    int32 i;
    int32 load_addr;
    int32 entry;
    int32 max_steps;
    int32 n;
    i = 0;
    while (i < 16) {
        st[i] = 0;
        i = i + 1;
    }
    if (argc < 2) {
        out_str("usage: tako <romfile> [load] [entry] [maxsteps]\n");
        return 2;
    }
    load_addr = 40960;
    entry = -1;
    max_steps = 0;
    if (argc >= 3) {
        load_addr = parse_hex(argv[2]);
        if (load_addr < 0) {
            out_str("tako: bad load address\n");
            return 2;
        }
    }
    if (argc >= 4) {
        entry = parse_hex(argv[3]);
        if (entry < 0) {
            out_str("tako: bad entry address\n");
            return 2;
        }
    }
    if (entry < 0) {
        entry = load_addr;
    }
    if (argc >= 5) {
        max_steps = parse_dec(argv[4]);
        if (max_steps < 0) {
            out_str("tako: bad maxsteps\n");
            return 2;
        }
    }
    n = port_load(st, argv[1], load_addr);
    cfg16_set(0, load_addr);
    cfg16_set(2, load_addr + n);
    if (n < 0) {
        out_str("tako: cannot open ");
        out_str(argv[1]);
        out_str("\n");
        return 1;
    }
    out_str("tako: loaded ");
    out_str(argv[1]);
    out_str(" at $");
    out_hex(load_addr, 4);
    out_str(" entry $");
    out_hex(entry, 4);
    out_str("\n");

    st[R_SP] = 255;
    st[R_P] = F_U | F_I;
    st[R_PC] = entry;
    while (st[R_HALT] == 0) {
#ifdef TAKO_HOST
        /* フィードバックレジスタの割り込みを命令境界で
         * 取り込む (Dormann interrupt test 用ハーネス)。
         * NMI は立ち上がりのラッチ、IRQ はレベルで I=0
         * のときだけ。KosabaOS 向けには入らない */
        if (g_fb_diag) {
            out_str("\ntako: feedback diag stop\n");
            return 0;
        }
        if (g_fb_nmi_pend) {
            g_fb_nmi_pend = 0;
            do_interrupt(st, 65530);
        } else if ((g_fb_val & 1) && !(st[R_P] & F_I)) {
            do_interrupt(st, 65534);
        }
#endif
        if (mon_trap(st)) {
            st[R_STEPS] = st[R_STEPS] + 1;
        } else {
            step(st);
        }
        if (max_steps > 0 && st[R_STEPS] >= max_steps) {
            out_str("\ntako: step limit reached at $");
            out_hex(st[R_PC], 4);
            out_str("\n");
            return 0;
        }
    }
    if (st[R_HALT] == 1) {
        out_str("\ntako: bad opcode $");
        out_hex(st[R_BADOP], 2);
        out_str(" at $");
        out_hex(st[R_BADPC], 4);
        out_str("\n");
        return 3;
    }
    if (st[R_HALT] == 3) {
        out_str("\ntako: stop at $");
        out_hex(st[R_PC], 4);
        out_str("\n");
    }
    if (st[R_HALT] == 4) {
        out_str("\ntako: exit (ESC)\n");
    }
    return 0;
}
