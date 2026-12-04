/*
 * cn: 终端语法高亮——按规则给屏幕文本着色的匹配器。
 *
 * terminal.c 在每次重画前，把一行的显示内容编码成 UTF-8 交给这里，
 * 取回「每个字节命中了第几条规则」，再把颜色写进显示副本的前景色位。
 * 本模块不读写终端的行缓冲，也不依赖 Conf：规则文本由调用方提供。
 * 配置面板与单元测试直接使用解析、格式化、校验这三个纯函数。
 *
 * 规则文本每行一条，三个字段以制表符分隔：
 *     匹配内容 <TAB> 颜色索引 <TAB> 标志位
 * 空行与只有空白字符的行被忽略。格式与默认规则见 conf.h 开头的
 * CN_HL_DEFAULT_RULES 注释。
 *
 * 返回给调用方的字符串（cn_hl_format_line、cn_highlight_validate 的
 * 结果）一律用 sfree() 释放。
 */
#ifndef PUTTY_CN_HIGHLIGHT_H
#define PUTTY_CN_HIGHLIGHT_H

#include <stdbool.h>
#include <stddef.h>

/* 规则标志位，可以相加 */
#define CN_HL_F_REGEX   0x01    /* 匹配内容按正则解释；否则为字面量 */
#define CN_HL_F_CASE    0x02    /* 区分大小写；默认不区分 */
#define CN_HL_F_WORD    0x04    /* 整词：命中内容的前后不能是英文字母、
                                   数字或下划线 */
#define CN_HL_F_BOLD    0x08    /* 命中文字加粗 */
#define CN_HL_F_UNDER   0x10    /* 命中文字加下划线 */
#define CN_HL_F_ALL     0x1F

/* 规则条数上限：命中结果用一字节表示规则序号，0 表示未命中 */
#define CN_HL_MAX_RULES 255

/* 合法颜色索引的上限。调色板共 262 项（putty.h 的 OSC4_NCOLOURS）：
 * 0-15 为 ANSI 色，16-255 为扩展色，256-261 依次为默认前景、粗体前景、
 * 默认背景、粗体背景、光标文字、光标颜色。 */
#define CN_HL_MAX_COLOUR 261

/* 匹配结果的元素类型：规则序号（1 起）或 0 */
typedef unsigned char cn_hl_hit;

typedef struct cn_highlight cn_highlight;

/*
 * 解析规则文本并建立匹配器。无法解析的行会被跳过，正则无法编译的
 * 规则不参与匹配；需要向用户说明原因时先用 cn_highlight_validate。
 * 返回值始终非 NULL，rules 传 NULL 或空串表示没有任何规则。
 */
cn_highlight *cn_highlight_create(const char *rules);
void cn_highlight_free(cn_highlight *hl);

/* 实际生效的规则条数 */
int cn_highlight_count(const cn_highlight *hl);

/*
 * 对一行 UTF-8 文本（len 字节）匹配，hit[0..len-1] 写入命中的规则
 * 序号（1 起）或 0。规则按文本中的先后顺序优先：一个字节一旦被前面的
 * 规则命中，后面的规则不再覆盖它。hl 为 NULL 或规则数为 0 时把 hit
 * 全部清零。text 或 hit 为 NULL、len 为负时不做任何事。
 */
void cn_highlight_match(const cn_highlight *hl, const unsigned char *text,
                        int len, cn_hl_hit *hit);

/* 第 idx 条规则（1 起）的颜色索引与标志位；idx 越界时返回 -1 */
int cn_highlight_colour(const cn_highlight *hl, int idx);
int cn_highlight_flags(const cn_highlight *hl, int idx);

/*
 * 解析一行规则（不含结尾换行）。成功返回 true 并填写各输出参数；
 * 任何输出参数都可以传 NULL 表示不要。pattern 非 NULL 时收到匹配内容
 * 的副本（NUL 结尾，调用方 sfree()）；失败时不写 *pattern，调用方无需
 * 释放。line 不会被修改。
 * 失败返回 false，并把中文说明写入 err（err_size 字节，含结尾 NUL；
 * err 为 NULL 时忽略）。
 *
 * 失败情形：制表符不足两个、匹配内容为空、颜色索引不是 0 到
 * CN_HL_MAX_COLOUR 之间的十进制整数、标志位不是 0 到 CN_HL_F_ALL 之间的
 * 十进制整数。颜色与标志位两个字段里的首尾空白被忽略。
 */
bool cn_hl_parse_line(const char *line, char **pattern, int *colour,
                      int *flags, char *err, size_t err_size);

/*
 * 把一条规则格式化成一行文本（不含结尾换行，UTF-8）。匹配内容里的
 * 制表符与换行会被替换成空格。colour 或 flags 越界时按边界取值。
 */
char *cn_hl_format_line(const char *pattern, int colour, int flags);

/*
 * 校验一段规则文本。没有错误返回 NULL；否则返回第一条错误的中文说明
 * （形如「第 3 行：正则无法编译：缺失结束括号」）。rules 为 NULL、空串
 * 或只有空行时视为无错误。
 *
 * 检查项：每一行能否被 cn_hl_parse_line 解析；标为正则的规则能否编译
 * （按 PCRE2 语法）；规则条数是否超过 CN_HL_MAX_RULES。
 */
char *cn_highlight_validate(const char *rules);

/*
 * cn: 规则文本的按行编辑，给配置面板用。
 *
 * 行号都是物理行号（从 1 数，空行也算）。这些函数不改动传入的文本，
 * 返回新分配的文本（调用方 sfree()）；拼回时每行后面补一个换行符。
 * 行号越界、或者已经移到头时，返回原文的副本。
 */

/* 规则文本的物理行数（空行也算） */
int cn_hl_rules_lines(const char *rules);

/* 第 line 行的内容（不含换行符与回车）；越界返回 NULL */
char *cn_hl_rules_get(const char *rules, int line);

/* 把一条规则追加到末尾 */
char *cn_hl_rules_add(const char *rules, const char *text);

/* 用 text 替换第 line 行 */
char *cn_hl_rules_replace(const char *rules, int line, const char *text);

/* 删除第 line 行 */
char *cn_hl_rules_remove(const char *rules, int line);

/*
 * 把第 line 行与相邻的一条规则（跳过空行）交换位置；up 为 true 时往前
 * 换，false 时往后换。
 */
char *cn_hl_rules_move(const char *rules, int line, bool up);

/*
 * 从 from 出发找最近的一条非空行：forward 为 true 时找行号大于 from
 * 的第一条，否则找行号小于 from 的最后一条。from 传 0 表示从头找。
 * 找不到返回 0。
 */
int cn_hl_rules_neighbour(const char *rules, int from, bool forward);

/* 能被 cn_hl_parse_line 解析的规则条数（空行与坏行不算） */
int cn_hl_rules_count(const char *rules);

#endif /* PUTTY_CN_HIGHLIGHT_H */
