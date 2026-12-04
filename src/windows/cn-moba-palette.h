/*
 * cn: 读取 MobaXterm 的配色，换算成 PuTTY 调色板的 22 项颜色。
 *
 * MobaXterm 把配色存在 MobaXterm.ini 的 [Colors] 段，每项形如
 *     Red=255,96,96
 * 共 19 项：Black、BoldBlack、Red、BoldRed、Green、BoldGreen、Yellow、
 * BoldYellow、Blue、BoldBlue、Magenta、BoldMagenta、Cyan、BoldCyan、
 * White、BoldWhite、ForegroundColour、BackgroundColour、CursorColour。
 *
 * PuTTY 的 22 项里，19 项与上面一一对应；另外 3 项对方没有单独定义，
 * 取最接近的替代：粗体前景取 BoldWhite，粗体背景取 BoldBlack，光标
 * 文字取 BackgroundColour。界面在导入前要把这 3 个近似项告知用户。
 *
 * 本模块只读对方的文件，不写任何东西；解析部分与界面无关，可单独测试。
 * 包含本头文件之前需要先包含 putty.h（用到 Conf 与 CONF_NCOLOURS）。
 */
#ifndef PUTTY_CN_MOBA_PALETTE_H
#define PUTTY_CN_MOBA_PALETTE_H

#include <stdbool.h>
#include <stddef.h>

typedef struct cn_moba_palette {
    /*
     * PuTTY 调色板的 22 项，顺序与 putty.h 的 CONF_COLOUR_LIST 一致，
     * 每项依次为 R、G、B（0-255）。没有从对方文件里读到的项保持
     * 调用方填入的原值。
     */
    unsigned char rgb[CONF_NCOLOURS][3];

    /* 从对方文件里读到的颜色项数（0-19） */
    int found;
} cn_moba_palette;

/*
 * 在常见位置查找 MobaXterm.ini，依次是
 *   %APPDATA%\MobaXterm\MobaXterm.ini
 *   %USERPROFILE%\Documents\MobaXterm\MobaXterm.ini
 * 找到返回第一处的完整路径（UTF-8，调用方 sfree()），都没找到返回 NULL。
 */
char *cn_moba_palette_locate(void);

/*
 * 读取文件并解析其中所有可识别的 [Colors] 项，结果并入 pal（pal 的
 * rgb 需由调用方预先填好当前配色，未读到的项保持原值）。文件无法
 * 读取，或一个颜色项都没读到时返回 false，此时 pal 不变。
 * 文件编码不限：按字节解析，兼容带 BOM 的 UTF-8 与 UTF-16。
 */
bool cn_moba_palette_load(const char *utf8path, cn_moba_palette *pal);

/*
 * 解析已读入的文件内容（data 共 len 字节，不以 NUL 结尾）。语义同上，
 * 纯逻辑，供单元测试使用。返回 true 时 pal->rgb 与 pal->found 已填写；
 * 调用方须保证 pal->rgb 已预填。返回 false 时 pal 不变。
 */
bool cn_moba_palette_parse(const char *data, size_t len,
                           cn_moba_palette *pal);

/* 把 pal 的 22 项写入 Conf 的调色板（CONF_colours）。 */
void cn_moba_palette_apply(const cn_moba_palette *pal, Conf *conf);

#endif /* PUTTY_CN_MOBA_PALETTE_H */
