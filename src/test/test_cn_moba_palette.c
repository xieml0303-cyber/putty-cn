/*
 * cn: cn-moba-palette 的单元测试。样例文本是匿名化的：段名与键名照
 * MobaXterm.ini 的格式，取值是随手写的数字，不含任何真实配置。
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "putty.h"
#include "cn-moba-palette.h"

/* 链接进来的工具库会引用这些前端符号，测试程序自己给出桩实现
 * （与 test_lineedit.c 的做法一致） */
void modalfatalbox(const char *p, ...)
{
    va_list ap;
    fprintf(stderr, "FATAL ERROR: ");
    va_start(ap, p);
    vfprintf(stderr, p, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

const char *const appname = "test_cn_moba_palette";

char *platform_default_s(const char *name)
{ return NULL; }
bool platform_default_b(const char *name, bool def)
{ return def; }
int platform_default_i(const char *name, int def)
{ return def; }
FontSpec *platform_default_fontspec(const char *name)
{ return fontspec_new_default(); }
Filename *platform_default_filename(const char *name)
{ return filename_from_str(""); }

static int nfails;

#define CHECK(cond) do {                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n",                        \
                    __FILE__, __LINE__, #cond);                        \
            nfails++;                                                  \
        }                                                              \
    } while (0)

/* 解析一段以 NUL 结尾的文本 */
static bool pstr(const char *s, cn_moba_palette *pal)
{
    return cn_moba_palette_parse(s, strlen(s), pal);
}

/* 匿名样例：19 个颜色项，前后各放一个无关段，其中 [Misc] 与 [Font] 段里
 * 有同名键，用来确认段外的键不会被读进来 */
static const char sample_ansi[] =
    "[Misc]\r\n"
    "TermSaveToTxt=1\r\n"
    "Red=1,2,3\r\n"
    "[Colors]\r\n"
    "Black=11,12,13\r\n"
    "BoldBlack=21,22,23\r\n"
    "Red=31,32,33\r\n"
    "BoldRed=41,42,43\r\n"
    "Green=51,52,53\r\n"
    "BoldGreen=61,62,63\r\n"
    "Yellow=71,72,73\r\n"
    "BoldYellow=81,82,83\r\n"
    "Blue=91,92,93\r\n"
    "BoldBlue=101,102,103\r\n"
    "Magenta=111,112,113\r\n"
    "BoldMagenta=121,122,123\r\n"
    "Cyan=131,132,133\r\n"
    "BoldCyan=141,142,143\r\n"
    "White=151,152,153\r\n"
    "BoldWhite=161,162,163\r\n"
    "ForegroundColour=171,172,173\r\n"
    "BackgroundColour=181,182,183\r\n"
    "CursorColour=191,192,193\r\n"
    "SyntaxType=1\r\n"
    "[Font]\r\n"
    "Font2=Courier New\r\n"
    "Red=200,201,202\r\n";

/* 填一个可识别的初始值：每项 = (序号, 250-序号, 7)，方便确认哪些项
 * 没有被改动 */
static void fill_initial(cn_moba_palette *pal)
{
    int i;

    for (i = 0; i < CONF_NCOLOURS; i++) {
        pal->rgb[i][0] = (unsigned char)i;
        pal->rgb[i][1] = (unsigned char)(250 - i);
        pal->rgb[i][2] = 7;
    }
    pal->found = 0;
}

static bool untouched(const cn_moba_palette *pal, int index)
{
    return pal->rgb[index][0] == index &&
           pal->rgb[index][1] == 250 - index &&
           pal->rgb[index][2] == 7;
}

static void test_ansi(void)
{
    cn_moba_palette pal;

    fill_initial(&pal);
    CHECK(cn_moba_palette_parse(sample_ansi, sizeof(sample_ansi) - 1, &pal));
    CHECK(pal.found == 19);

    /* 16 个 ANSI 色与 3 个特殊色直接对应 */
    CHECK(pal.rgb[CONF_COLOUR_black][0] == 11);
    CHECK(pal.rgb[CONF_COLOUR_black_bold][1] == 22);
    CHECK(pal.rgb[CONF_COLOUR_red][2] == 33);
    CHECK(pal.rgb[CONF_COLOUR_red_bold][0] == 41);
    CHECK(pal.rgb[CONF_COLOUR_green][1] == 52);
    CHECK(pal.rgb[CONF_COLOUR_green_bold][2] == 63);
    CHECK(pal.rgb[CONF_COLOUR_yellow][0] == 71);
    CHECK(pal.rgb[CONF_COLOUR_yellow_bold][1] == 82);
    CHECK(pal.rgb[CONF_COLOUR_blue][2] == 93);
    CHECK(pal.rgb[CONF_COLOUR_blue_bold][0] == 101);
    CHECK(pal.rgb[CONF_COLOUR_magenta][1] == 112);
    CHECK(pal.rgb[CONF_COLOUR_magenta_bold][2] == 123);
    CHECK(pal.rgb[CONF_COLOUR_cyan][0] == 131);
    CHECK(pal.rgb[CONF_COLOUR_cyan_bold][1] == 142);
    CHECK(pal.rgb[CONF_COLOUR_white][2] == 153);
    CHECK(pal.rgb[CONF_COLOUR_white_bold][0] == 161);
    CHECK(pal.rgb[CONF_COLOUR_fg][1] == 172);
    CHECK(pal.rgb[CONF_COLOUR_bg][2] == 183);
    CHECK(pal.rgb[CONF_COLOUR_cursor_bg][0] == 191);

    /* 三个近似项：粗体前景取 BoldWhite，粗体背景取 BoldBlack，
     * 光标文字取 BackgroundColour */
    CHECK(pal.rgb[CONF_COLOUR_fg_bold][2] == 163);
    CHECK(pal.rgb[CONF_COLOUR_bg_bold][0] == 21);
    CHECK(pal.rgb[CONF_COLOUR_cursor_fg][1] == 182);

    /* 段外的同名键不生效：[Misc] 里的 1,2,3 与 [Font] 里的 200,201,202
     * 都没有盖掉 [Colors] 段的 Red */
    CHECK(pal.rgb[CONF_COLOUR_red][0] == 31);
    CHECK(pal.rgb[CONF_COLOUR_red][1] == 32);
}

static void test_bom_and_utf16(void)
{
    static const unsigned char le_bom[] = { 0xFF, 0xFE };
    static const unsigned char be_bom[] = { 0xFE, 0xFF };
    cn_moba_palette pal;
    size_t n = sizeof(sample_ansi) - 1, i;
    unsigned char *buf;
    char *utf8;

    /* 带 BOM 的 UTF-8 */
    buf = snewn(n + 3, unsigned char);
    buf[0] = 0xEF; buf[1] = 0xBB; buf[2] = 0xBF;
    memcpy(buf + 3, sample_ansi, n);
    fill_initial(&pal);
    CHECK(cn_moba_palette_parse((const char *)buf, n + 3, &pal));
    CHECK(pal.found == 19 && pal.rgb[CONF_COLOUR_cyan][0] == 131);
    sfree(buf);

    /* 带 BOM 的 UTF-16LE */
    buf = snewn(n * 2 + 2, unsigned char);
    memcpy(buf, le_bom, 2);
    for (i = 0; i < n; i++) {
        buf[2 + 2*i] = (unsigned char)sample_ansi[i];
        buf[3 + 2*i] = 0;
    }
    fill_initial(&pal);
    CHECK(cn_moba_palette_parse((const char *)buf, n * 2 + 2, &pal));
    CHECK(pal.found == 19 && pal.rgb[CONF_COLOUR_cyan_bold][2] == 143);
    sfree(buf);

    /* 带 BOM 的 UTF-16BE */
    buf = snewn(n * 2 + 2, unsigned char);
    memcpy(buf, be_bom, 2);
    for (i = 0; i < n; i++) {
        buf[2 + 2*i] = 0;
        buf[3 + 2*i] = (unsigned char)sample_ansi[i];
    }
    fill_initial(&pal);
    CHECK(cn_moba_palette_parse((const char *)buf, n * 2 + 2, &pal));
    CHECK(pal.found == 19 && pal.rgb[CONF_COLOUR_fg][0] == 171);
    sfree(buf);

    /* 不带 BOM 的 UTF-16LE：靠开头两个码元的形状识别 */
    buf = snewn(n * 2, unsigned char);
    for (i = 0; i < n; i++) {
        buf[2*i] = (unsigned char)sample_ansi[i];
        buf[2*i+1] = 0;
    }
    fill_initial(&pal);
    CHECK(cn_moba_palette_parse((const char *)buf, n * 2, &pal));
    CHECK(pal.found == 19 && pal.rgb[CONF_COLOUR_bg][0] == 181);
    sfree(buf);

    /* 段名之前有多字节内容也不影响（样例里放一个中文键名） */
    utf8 = dupstr("[Misc]\n\xe4\xb8\xbb\xe6\x9c\xba=x\n[Colors]\nRed=5,6,7\n");
    fill_initial(&pal);
    CHECK(pstr(utf8, &pal));
    CHECK(pal.found == 1);
    CHECK(pal.rgb[CONF_COLOUR_red][0] == 5 &&
          pal.rgb[CONF_COLOUR_red][1] == 6 &&
          pal.rgb[CONF_COLOUR_red][2] == 7);
    CHECK(untouched(&pal, CONF_COLOUR_green));
    sfree(utf8);
}

static void test_rejects(void)
{
    static const char bad[] =
        "[Colors]\n"
        "Red=300,0,0\n"          /* 分量越界 */
        "Green=1,2\n"            /* 少一个分量 */
        "Blue=1,2,x\n"           /* 不是数字 */
        "Cyan=1,2,3,4\n"         /* 多一个分量：前三项生效 */
        "Magenta=1,,3\n"         /* 空分量 */
        "Yellow=\n";             /* 没有取值 */
    cn_moba_palette pal, before;

    /* 没有颜色段：返回 false，pal 不变 */
    fill_initial(&pal);
    before = pal;
    CHECK(!pstr("[Misc]\nRed=1,2,3\n", &pal));
    CHECK(memcmp(&pal, &before, sizeof(pal)) == 0);

    /* 空数据与 NULL */
    CHECK(!pstr("", &pal));
    CHECK(!cn_moba_palette_parse(NULL, 10, &pal));
    CHECK(!pstr("Red=1,2,3", NULL));

    /* 取值非法的项不写入、不计数；同一文件里其余合法项照常 */
    fill_initial(&pal);
    CHECK(pstr(bad, &pal));
    CHECK(pal.found == 1);
    CHECK(untouched(&pal, CONF_COLOUR_red));
    CHECK(untouched(&pal, CONF_COLOUR_green));
    CHECK(untouched(&pal, CONF_COLOUR_blue));
    CHECK(untouched(&pal, CONF_COLOUR_magenta));
    CHECK(untouched(&pal, CONF_COLOUR_yellow));
    CHECK(pal.rgb[CONF_COLOUR_cyan][0] == 1 &&
          pal.rgb[CONF_COLOUR_cyan][1] == 2 &&
          pal.rgb[CONF_COLOUR_cyan][2] == 3);

    /* 大小写与空白不敏感 */
    fill_initial(&pal);
    CHECK(pstr("  [colors]  \r\n  red = 9 , 8 , 7 \r\n", &pal));
    CHECK(pal.found == 1);
    CHECK(pal.rgb[CONF_COLOUR_red][0] == 9 &&
          pal.rgb[CONF_COLOUR_red][1] == 8 &&
          pal.rgb[CONF_COLOUR_red][2] == 7);

    /* 文件里没有结尾换行 */
    fill_initial(&pal);
    CHECK(pstr("[Colors]\nRed=1,2,3", &pal));
    CHECK(pal.found == 1 && pal.rgb[CONF_COLOUR_red][2] == 3);
}

static void test_apply(void)
{
    cn_moba_palette pal;
    Conf *conf;
    int i, c;

    fill_initial(&pal);
    conf = conf_new();
    cn_moba_palette_apply(&pal, conf);
    for (i = 0; i < CONF_NCOLOURS; i++) {
        CHECK(conf_get_int_int(conf, CONF_colours, i*3+0) == i);
        CHECK(conf_get_int_int(conf, CONF_colours, i*3+1) == 250 - i);
        CHECK(conf_get_int_int(conf, CONF_colours, i*3+2) == 7);
    }
    for (c = 0; c < 3; c++)
        pal.rgb[CONF_COLOUR_green][c] = 1 + c;
    cn_moba_palette_apply(&pal, conf);
    CHECK(conf_get_int_int(conf, CONF_colours, CONF_COLOUR_green*3+0) == 1);
    CHECK(conf_get_int_int(conf, CONF_colours, CONF_COLOUR_green*3+1) == 2);
    CHECK(conf_get_int_int(conf, CONF_colours, CONF_COLOUR_green*3+2) == 3);
    conf_free(conf);
}

static void test_load(void)
{
    cn_moba_palette pal, before;
    char *located;

    /* 读不到的路径：返回 false，pal 不变 */
    fill_initial(&pal);
    before = pal;
    CHECK(!cn_moba_palette_load("Z:\\no\\such\\dir\\MobaXterm.ini", &pal));
    CHECK(memcmp(&pal, &before, sizeof(pal)) == 0);

    /* 自动定位：这台机器上装没装 MobaXterm 都不应出错；找到了就一定能读 */
    located = cn_moba_palette_locate();
    if (!located) {
        printf("locate: not found on this machine (load check skipped)\n");
    } else {
        printf("locate: found (path withheld)\n");
        fill_initial(&pal);
        CHECK(cn_moba_palette_load(located, &pal));
        CHECK(pal.found >= 1 && pal.found <= 19);
        sfree(located);
    }
}

int main(void)
{
    test_ansi();
    test_bom_and_utf16();
    test_rejects();
    test_apply();
    test_load();

    if (nfails) {
        printf("test_cn_moba_palette: %d FAILURE(S)\n", nfails);
        return 1;
    }
    printf("test_cn_moba_palette: all tests passed\n");
    return 0;
}
