/*
 * cn: 终端语法高亮的匹配器（2026-12-05）。接口语义见 cn-highlight.h，
 * 规则格式与默认规则见 conf.h 开头的 CN_HL_DEFAULT_RULES 注释。
 *
 * 关键词规则在这里手工做子串查找：大小写折叠只认 ASCII 字母，既不改动
 * 调用方的文本，也不依赖平台的 strcasestr。正则规则用 PCRE2 的 8 位
 * 接口，建立匹配器时编译一次，之后每次匹配只调用 pcre2_match。
 *
 * PCRE2 是静态链入的（原因见根 CMakeLists.txt），运行时不依赖它的 DLL；
 * 没有 PCRE2 的构建（未定义 CN_HIGHLIGHT_PCRE2）只支持关键词规则。
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "putty.h"

#include "cn-highlight.h"

#ifdef CN_HIGHLIGHT_PCRE2
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

/*
 * 每条正则规则处理一行时最多回溯这些步、最多嵌套这么深，到了就放弃
 * 这一行的这条规则。病态正则（例如一长串 (.+)+ 后面接一个对不上的
 * 字符）的步数随文本长度指数增长，没有上限会拖死绘制。
 */
#define CN_HL_MATCH_LIMIT 1000000
#define CN_HL_DEPTH_LIMIT 10000
#endif

struct cn_hl_rule {
    char *text;                     /* 匹配内容 */
    int textlen;
    int colour;
    int flags;
    unsigned char *fold;            /* 关键词规则不区分大小写时：ASCII
                                       字母折叠成小写的副本；否则 NULL */
#ifdef CN_HIGHLIGHT_PCRE2
    pcre2_code *code;               /* 正则规则：预编译的模式 */
    pcre2_match_data *md;           /* 偏移量数组，按模式预分配 */
#endif
};

struct cn_highlight {
    struct cn_hl_rule *rules;
    int count;
#ifdef CN_HIGHLIGHT_PCRE2
    pcre2_match_context *mctx;      /* 带上限的匹配上下文，各规则共用 */
#endif
};

/* 空白字符：颜色与标志位两个字段首尾的这些字符被忽略 */
static bool cn_hl_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\v' || c == '\f';
}

/* 把中文说明按 printf 格式写进 err，保证以 NUL 结尾 */
static void cn_hl_set_err(char *err, size_t err_size, const char *fmt, ...)
    PRINTF_LIKE(3, 4);

static void cn_hl_set_err(char *err, size_t err_size, const char *fmt, ...)
{
    va_list ap;

    if (!err || err_size == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
    err[err_size - 1] = '\0';
}

/* 只折叠 ASCII 字母；UTF-8 多字节字符的每个字节都不在这个范围里 */
static unsigned char cn_hl_fold(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32) : c;
}

static bool cn_hl_word_char(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
}

/* 命中区间 [b, e) 前后紧邻的字符不能是英文字母、数字或下划线 */
static bool cn_hl_word_ok(const unsigned char *text, int len, int b, int e)
{
    if (b > 0 && cn_hl_word_char(text[b-1]))
        return false;
    if (e < len && cn_hl_word_char(text[e]))
        return false;
    return true;
}

/* 复制 s 的前 n 个字节并补上 NUL */
static char *cn_hl_dupn(const char *s, size_t n)
{
    char *out = snewn(n + 1, char);

    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

/*
 * 解析一个十进制整数字段（s 起 n 字节，不以 NUL 结尾）。首尾空白忽略；
 * 没有数字、带有多余字符、超出 [lo, hi] 都算失败，失败时不写 *out。
 */
static bool parse_int_field(const char *s, size_t n, int lo, int hi,
                            int *out)
{
    char buf[32];
    char *end;
    long v;

    while (n > 0 && cn_hl_space(*s)) { s++; n--; }
    while (n > 0 && cn_hl_space(s[n-1])) n--;
    if (n == 0 || n >= sizeof(buf))
        return false;
    memcpy(buf, s, n);
    buf[n] = '\0';
    v = strtol(buf, &end, 10);
    if (end == buf || *end != '\0' || v < lo || v > hi)
        return false;
    *out = (int)v;
    return true;
}

/*
 * 解析一行规则（line 起 n 字节，不以 NUL 结尾）。cn_hl_parse_line 是
 * 它对整串的包装。三个字段全部校验通过之后才写输出参数，所以失败时
 * 不会留下要调用方释放的副本。
 */
static bool parse_line_n(const char *line, size_t n, char **pattern,
                         int *colour, int *flags, char *err, size_t err_size)
{
    const char *t1 = memchr(line, '\t', n);
    const char *t2 = t1 ? memchr(t1 + 1, '\t',
                                 n - (size_t)(t1 + 1 - line)) : NULL;
    size_t k1, k2;
    int c, f;

    if (!t1 || !t2) {
        cn_hl_set_err(err, err_size,
                      "字段不全：每行应为「匹配内容、颜色索引、标志位」"
                      "三段，用制表符分隔");
        return false;
    }
    k1 = t1 - line;
    k2 = t2 - line;
    if (k1 == 0) {
        cn_hl_set_err(err, err_size, "匹配内容为空");
        return false;
    }
    if (!parse_int_field(t1 + 1, k2 - k1 - 1, 0, CN_HL_MAX_COLOUR, &c)) {
        cn_hl_set_err(err, err_size,
                      "颜色索引应是 0 到 %d 之间的整数", CN_HL_MAX_COLOUR);
        return false;
    }
    if (!parse_int_field(t2 + 1, n - k2 - 1, 0, CN_HL_F_ALL, &f)) {
        cn_hl_set_err(err, err_size,
                      "标志位应是 0 到 %d 之间的整数", CN_HL_F_ALL);
        return false;
    }
    if (pattern)
        *pattern = cn_hl_dupn(line, k1);
    if (colour)
        *colour = c;
    if (flags)
        *flags = f;
    return true;
}

static bool blank_line(const char *s, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++)
        if (!cn_hl_space(s[i]))
            return false;
    return true;
}

/*
 * 逐行遍历规则文本：把 *cursor 推进到下一行的开头，并给出这一行的
 * 起止（不含换行符，结尾的回车也已去掉）。调用方保证 **cursor 不是
 * NUL；没有更多行时不再调用。
 */
static void next_line(const char **cursor, const char **line, size_t *len)
{
    const char *p = *cursor, *q = strchr(p, '\n');
    size_t n = q ? (size_t)(q - p) : strlen(p);

    *cursor = q ? q + 1 : p + n;
    if (n > 0 && p[n-1] == '\r')
        n--;
    *line = p;
    *len = n;
}

/*
 * 关键词规则不区分大小写时，把匹配内容里的 ASCII 大写字母换成小写存
 * 一份，匹配时对文本做同样的折叠再比较。用不上（正则规则、区分大小
 * 写）或没有大写字母时返回 NULL，匹配时直接用原文。
 */
static unsigned char *make_fold(const char *text, int flags)
{
    size_t i, n = strlen(text);
    unsigned char *fold = NULL;

    if (flags & (CN_HL_F_REGEX | CN_HL_F_CASE))
        return NULL;
    for (i = 0; i < n; i++) {
        if (text[i] >= 'A' && text[i] <= 'Z') {
            fold = snewn(n + 1, unsigned char);
            break;
        }
    }
    if (!fold)
        return NULL;
    for (i = 0; i <= n; i++)
        fold[i] = cn_hl_fold((unsigned char)text[i]);
    return fold;
}

/* 比较文本与模式的前 n 个字节；fold 为 true 时两边都先折叠 ASCII 大小写 */
static bool same_bytes(const unsigned char *a, const unsigned char *b,
                       int n, bool fold)
{
    int i;

    for (i = 0; i < n; i++) {
        unsigned char ca = a[i], cb = b[i];

        if (fold ? cn_hl_fold(ca) != cn_hl_fold(cb) : ca != cb)
            return false;
    }
    return true;
}

/*
 * 关键词规则：逐位置做子串查找。命中的区间互不重叠（从命中区间的
 * 末尾继续找）；整词判断不通过的这一次出现不算，从下一个位置继续。
 */
static void match_keyword(const struct cn_hl_rule *r, int idx,
                          const unsigned char *text, int len,
                          cn_hl_hit *hit)
{
    const unsigned char *pat = r->fold ? r->fold
                                       : (const unsigned char *)r->text;
    bool fold = (r->flags & CN_HL_F_CASE) == 0;
    int plen = r->textlen, pos = 0, k;

    if (plen == 0 || plen > len)
        return;
    while (pos <= len - plen) {
        if (!same_bytes(text + pos, pat, plen, fold)) {
            pos++;
            continue;
        }
        if ((r->flags & CN_HL_F_WORD) &&
            !cn_hl_word_ok(text, len, pos, pos + plen)) {
            pos++;
            continue;
        }
        for (k = 0; k < plen; k++)
            if (!hit[pos + k])
                hit[pos + k] = (cn_hl_hit)idx;
        pos += plen;
    }
}

#ifdef CN_HIGHLIGHT_PCRE2

/* PCRE2 常见编译错误的中文说明；没列到的用库自带的英文消息 */
static const struct { int code; const char *zh; } cn_hl_pcre2_errors[] = {
    { PCRE2_ERROR_END_BACKSLASH,                "模式以反斜杠结尾" },
    { PCRE2_ERROR_END_BACKSLASH_C,              "\\c 之后没有字符" },
    { PCRE2_ERROR_UNKNOWN_ESCAPE,               "反斜杠之后是无法识别的字符" },
    { PCRE2_ERROR_QUANTIFIER_OUT_OF_ORDER,      "量词花括号里的上下限颠倒" },
    { PCRE2_ERROR_QUANTIFIER_TOO_BIG,           "量词花括号里的数字太大" },
    { PCRE2_ERROR_MISSING_SQUARE_BRACKET,       "字符类缺少结束的方括号" },
    { PCRE2_ERROR_ESCAPE_INVALID_IN_CLASS,      "字符类里有无效的转义序列" },
    { PCRE2_ERROR_CLASS_RANGE_ORDER,            "字符类里的范围颠倒（例如 [z-a]）" },
    { PCRE2_ERROR_QUANTIFIER_INVALID,           "量词前面没有可重复的内容" },
    { PCRE2_ERROR_INVALID_AFTER_PARENS_QUERY,   "(? 之后是无法识别的字符" },
    { PCRE2_ERROR_POSIX_CLASS_NOT_IN_CLASS,     "POSIX 字符类只能用在字符类里面" },
    { PCRE2_ERROR_POSIX_NO_SUPPORT_COLLATING,   "不支持 POSIX 排序元素" },
    { PCRE2_ERROR_MISSING_CLOSING_PARENTHESIS,  "缺少结束括号" },
    { PCRE2_ERROR_BAD_SUBPATTERN_REFERENCE,     "引用了不存在的分组" },
    { PCRE2_ERROR_MISSING_COMMENT_CLOSING,      "注释 (?# 缺少结束括号" },
    { PCRE2_ERROR_PARENTHESES_NEST_TOO_DEEP,    "括号嵌套太深" },
    { PCRE2_ERROR_PATTERN_TOO_LARGE,            "模式太长" },
    { PCRE2_ERROR_HEAP_FAILED,                  "内存不足" },
    { PCRE2_ERROR_UNMATCHED_CLOSING_PARENTHESIS, "多余的结束括号" },
    { PCRE2_ERROR_MISSING_CONDITION_CLOSING,    "条件分组缺少结束括号" },
    { PCRE2_ERROR_LOOKBEHIND_NOT_FIXED_LENGTH,  "后行断言的长度必须是固定值" },
    { PCRE2_ERROR_ZERO_RELATIVE_REFERENCE,      "相对分组引用不能为 0" },
    { PCRE2_ERROR_PARENTHESES_STACK_CHECK,      "括号嵌套太深" },
    { PCRE2_ERROR_CODE_POINT_TOO_BIG,           "\\x{} 或 \\o{} 里的码点太大" },
    { PCRE2_ERROR_LOOKBEHIND_TOO_COMPLICATED,   "后行断言太复杂" },
    { PCRE2_ERROR_LOOKBEHIND_INVALID_BACKSLASH_C, "UTF-8 模式下后行断言里不能用 \\C" },
    { PCRE2_ERROR_UNSUPPORTED_ESCAPE_SEQUENCE,  "不支持 \\F、\\L、\\l、\\N{名字}、\\U、\\u" },
    { PCRE2_ERROR_UNKNOWN_POSIX_CLASS,          "未知的 POSIX 字符类名" },
    { PCRE2_ERROR_UNRECOGNIZED_AFTER_QUERY_P,   "(?P 之后是无法识别的字符" },
    { PCRE2_ERROR_MISSING_NAME_TERMINATOR,      "分组名缺少结束的尖括号或单引号" },
    { PCRE2_ERROR_DUPLICATE_SUBPATTERN_NAME,    "两个分组用了同一个名字" },
    { PCRE2_ERROR_INVALID_SUBPATTERN_NAME,      "分组名不能以数字开头" },
    { PCRE2_ERROR_UNICODE_PROPERTIES_UNAVAILABLE, "此版本的正则库不支持 \\P、\\p、\\X" },
    { PCRE2_ERROR_MALFORMED_UNICODE_PROPERTY,   "\\P 或 \\p 的写法有误" },
    { PCRE2_ERROR_UNKNOWN_UNICODE_PROPERTY,     "\\P 或 \\p 之后的属性名未知" },
    { PCRE2_ERROR_SUBPATTERN_NAME_TOO_LONG,     "分组名太长" },
    { PCRE2_ERROR_TOO_MANY_NAMED_SUBPATTERNS,   "命名分组太多" },
    { PCRE2_ERROR_CLASS_INVALID_RANGE,          "字符类里有无效的范围" },
    { PCRE2_ERROR_BACKSLASH_O_MISSING_BRACE,    "\\o 之后缺少左花括号" },
    { PCRE2_ERROR_BACKSLASH_G_SYNTAX,           "\\g 之后缺少分组名或分组编号" },
    { PCRE2_ERROR_PARENS_QUERY_R_MISSING_CLOSING, "递归调用 (?R) 之后必须是结束括号" },
    { PCRE2_ERROR_VERB_UNKNOWN,                 "无法识别的 (*VERB) 写法" },
    { PCRE2_ERROR_SUBPATTERN_NUMBER_TOO_BIG,    "分组编号太大" },
    { PCRE2_ERROR_SUBPATTERN_NAME_EXPECTED,     "这里应为分组名" },
    { PCRE2_ERROR_INVALID_HEXADECIMAL,          "\\x{} 里不是十六进制数字" },
    { PCRE2_ERROR_BACKSLASH_C_SYNTAX,           "\\c 之后必须是可打印的 ASCII 字符" },
    { PCRE2_ERROR_BACKSLASH_K_SYNTAX,           "\\k 之后缺少分组名" },
    { PCRE2_ERROR_BACKSLASH_N_IN_CLASS,         "字符类里不支持 \\N" },
    { PCRE2_ERROR_UNICODE_DISALLOWED_CODE_POINT, "不允许的码点（代理区 U+D800 到 U+DFFF）" },
    { PCRE2_ERROR_BACKSLASH_U_CODE_POINT_TOO_BIG, "\\u 序列里的码点太大" },
    { PCRE2_ERROR_MISSING_OCTAL_OR_HEX_DIGITS,  "\\x、\\o 或 \\N{U+} 之后缺少数字" },
    { PCRE2_ERROR_BACKSLASH_C_CALLER_DISABLED,  "不支持 \\C（只匹配单个字节）" },
    { PCRE2_ERROR_PATTERN_TOO_COMPLICATED,      "模式太复杂" },
    { PCRE2_ERROR_LOOKBEHIND_TOO_LONG,          "后行断言太长" },
    { PCRE2_ERROR_PATTERN_STRING_TOO_LONG,      "模式字符串太长" },
    { PCRE2_ERROR_TOO_MANY_CAPTURES,            "捕获分组太多" },
    { PCRE2_ERROR_BACKSLASH_K_IN_LOOKAROUND,    "\\K 不能用在环视断言里" },
    { PCRE2_ERROR_MISSING_OPENING_PARENTHESIS,  "缺少开始括号" },
};

/*
 * 把 PCRE2 的编译错误码写成说明文字。有中文对照的直接返回；没有的用
 * 库自带的英文消息（写到 buf）并附上错误码。
 */
static const char *cn_hl_pcre2_strerror(int code, char *buf, size_t bufsz)
{
    PCRE2_UCHAR en[256];
    size_t i;

    for (i = 0; i < lenof(cn_hl_pcre2_errors); i++)
        if (cn_hl_pcre2_errors[i].code == code)
            return cn_hl_pcre2_errors[i].zh;
    if (pcre2_get_error_message(code, en, sizeof(en)) > 0)
        snprintf(buf, bufsz, "%s（错误码 %d）", (char *)en, code);
    else
        snprintf(buf, bufsz, "错误码 %d", code);
    return buf;
}

/*
 * 编译一条正则规则。成功返回 true，结果写进 *out（调用方
 * pcre2_code_free）；失败返回 false，中文说明写进 err。
 *
 * UTF 与 UCP 让 \d、\w 这些按 Unicode 码点工作。NEVER_BACKSLASH_C 禁掉
 * 「只匹配一个字节」的 \C：UTF-8 模式下它可能把命中区间切在多字节
 * 字符的中间，后面的匹配起点就落不到字符边界上了。
 */
static bool cn_hl_compile(const char *pattern, int flags, pcre2_code **out,
                          char *err, size_t err_size)
{
    uint32_t options = PCRE2_UTF | PCRE2_UCP | PCRE2_NEVER_BACKSLASH_C;
    int errorcode;
    PCRE2_SIZE erroroffset;
    pcre2_code *code;
    char enbuf[320];

    if (!(flags & CN_HL_F_CASE))
        options |= PCRE2_CASELESS;
    code = pcre2_compile((PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED, options,
                         &errorcode, &erroroffset, NULL);
    if (code) {
        *out = code;
        return true;
    }
    /* erroroffset 是模式里的字节位置，纯 ASCII 的模式就是字符序号 */
    cn_hl_set_err(err, err_size, "%s（位置 %lu）",
                  cn_hl_pcre2_strerror(errorcode, enbuf, sizeof(enbuf)),
                  (unsigned long)erroroffset);
    return false;
}

/*
 * 正则规则：找出一行里全部不重叠的命中，起点是上一次命中的结束偏移。
 * 空匹配时起点前进到下一个码点（跳过 UTF-8 的续字节），不会死循环。
 *
 * pcre2_match 返回负值而不是「没命中」时，这条规则放弃这一行的剩余
 * 部分，之前已经写进 hit 的结果不变，关键词规则也不受影响。负值有
 * 两种来源：回溯超过上限；主题不是合法 UTF-8。后者是整段检查：从起点
 * 到行尾有一处不合法就返回负值，哪怕命中本身在不合法的字节之前就能
 * 完成（实测），所以一行里有坏字节时正则规则对整行都不会命中。终端
 * 层把显示字符编码成 UTF-8 时保证得到合法序列（terminal.c 的
 * cn_hl_utf8），这里只是兜底。
 */
static void match_regex(const cn_highlight *hl, const struct cn_hl_rule *r,
                        int idx, const unsigned char *text, int len,
                        cn_hl_hit *hit)
{
    PCRE2_SIZE start = 0;

    while (start <= (PCRE2_SIZE)len) {
        PCRE2_SIZE b, e, i;
        int rc = pcre2_match(r->code, text, (PCRE2_SIZE)len, start, 0,
                             r->md, hl->mctx);

        if (rc < 0)
            break;
        b = pcre2_get_ovector_pointer(r->md)[0];
        e = pcre2_get_ovector_pointer(r->md)[1];
        if (e > (PCRE2_SIZE)len)
            break;
        if (e > b) {
            if (!(r->flags & CN_HL_F_WORD) ||
                cn_hl_word_ok(text, len, (int)b, (int)e)) {
                for (i = b; i < e; i++)
                    if (!hit[i])
                        hit[i] = (cn_hl_hit)idx;
            }
            start = e;
        } else {
            start = b + 1;
            while (start < (PCRE2_SIZE)len && (text[start] & 0xC0) == 0x80)
                start++;
        }
    }
}

#endif /* CN_HIGHLIGHT_PCRE2 */

cn_highlight *cn_highlight_create(const char *rules)
{
    cn_highlight *hl = snew(cn_highlight);
    const char *cursor = rules;
    size_t rulecapacity = 0;        /* sgrowarray 要求容量是 size_t */
#ifdef CN_HIGHLIGHT_PCRE2
    bool need_mctx = false;
#endif

    hl->rules = NULL;
    hl->count = 0;
#ifdef CN_HIGHLIGHT_PCRE2
    hl->mctx = NULL;
#endif

    /* 解析不了的行、编译不了的正则规则直接跳过：匹配器里只有能用的
     * 规则。要向用户说明哪一行有问题，用 cn_highlight_validate。 */
    while (cursor && *cursor && hl->count < CN_HL_MAX_RULES) {
        const char *line;
        size_t len;
        struct cn_hl_rule *r;
        char *pattern;
        int colour, flags;
#ifdef CN_HIGHLIGHT_PCRE2
        pcre2_code *code = NULL;
#endif

        next_line(&cursor, &line, &len);
        if (blank_line(line, len))
            continue;
        if (!parse_line_n(line, len, &pattern, &colour, &flags, NULL, 0))
            continue;
#ifdef CN_HIGHLIGHT_PCRE2
        if ((flags & CN_HL_F_REGEX) &&
            !cn_hl_compile(pattern, flags, &code, NULL, 0)) {
            sfree(pattern);
            continue;
        }
#endif
        sgrowarray(hl->rules, rulecapacity, hl->count + 1);
        r = &hl->rules[hl->count++];
        r->text = pattern;
        r->textlen = (int)strlen(pattern);
        r->colour = colour;
        r->flags = flags;
        r->fold = make_fold(pattern, flags);
#ifdef CN_HIGHLIGHT_PCRE2
        r->code = code;
        r->md = code ? pcre2_match_data_create_from_pattern(code, NULL)
                     : NULL;
        if (code)
            need_mctx = true;
#endif
    }

#ifdef CN_HIGHLIGHT_PCRE2
    if (need_mctx) {
        hl->mctx = pcre2_match_context_create(NULL);
        if (hl->mctx) {
            pcre2_set_match_limit(hl->mctx, CN_HL_MATCH_LIMIT);
            pcre2_set_depth_limit(hl->mctx, CN_HL_DEPTH_LIMIT);
        }
    }
#endif
    return hl;
}

void cn_highlight_free(cn_highlight *hl)
{
    int i;

    if (!hl)
        return;
    for (i = 0; i < hl->count; i++) {
        sfree(hl->rules[i].text);
        sfree(hl->rules[i].fold);
#ifdef CN_HIGHLIGHT_PCRE2
        if (hl->rules[i].code)
            pcre2_code_free(hl->rules[i].code);
        if (hl->rules[i].md)
            pcre2_match_data_free(hl->rules[i].md);
#endif
    }
    sfree(hl->rules);
#ifdef CN_HIGHLIGHT_PCRE2
    if (hl->mctx)
        pcre2_match_context_free(hl->mctx);
#endif
    sfree(hl);
}

int cn_highlight_count(const cn_highlight *hl)
{
    return hl ? hl->count : 0;
}

void cn_highlight_match(const cn_highlight *hl, const unsigned char *text,
                        int len, cn_hl_hit *hit)
{
    int i;

    if (!hit || !text || len <= 0)
        return;
    if (!hl || hl->count == 0) {
        memset(hit, 0, len);
        return;
    }
    memset(hit, 0, len);
    for (i = 0; i < hl->count; i++) {
        const struct cn_hl_rule *r = &hl->rules[i];

#ifdef CN_HIGHLIGHT_PCRE2
        if (r->flags & CN_HL_F_REGEX)
            match_regex(hl, r, i + 1, text, len, hit);
        else
#endif
            match_keyword(r, i + 1, text, len, hit);
    }
}

int cn_highlight_colour(const cn_highlight *hl, int idx)
{
    if (!hl || idx < 1 || idx > hl->count)
        return -1;
    return hl->rules[idx - 1].colour;
}

int cn_highlight_flags(const cn_highlight *hl, int idx)
{
    if (!hl || idx < 1 || idx > hl->count)
        return -1;
    return hl->rules[idx - 1].flags;
}

bool cn_hl_parse_line(const char *line, char **pattern, int *colour,
                      int *flags, char *err, size_t err_size)
{
    if (!line) {
        cn_hl_set_err(err, err_size, "规则为空指针");
        return false;
    }
    return parse_line_n(line, strlen(line), pattern, colour, flags,
                        err, err_size);
}

char *cn_hl_format_line(const char *pattern, int colour, int flags)
{
    size_t i, n;
    char *clean, *out;

    if (!pattern)
        pattern = "";
    n = strlen(pattern);
    clean = snewn(n + 1, char);
    for (i = 0; i <= n; i++) {
        char c = pattern[i];

        clean[i] = (c == '\t' || c == '\r' || c == '\n') ? ' ' : c;
    }
    if (colour < 0)
        colour = 0;
    if (colour > CN_HL_MAX_COLOUR)
        colour = CN_HL_MAX_COLOUR;
    flags &= CN_HL_F_ALL;
    out = dupprintf("%s\t%d\t%d", clean, colour, flags);
    sfree(clean);
    return out;
}

char *cn_highlight_validate(const char *rules)
{
    const char *cursor = rules;
    char errbuf[320];
    char *result = NULL;
    int lineno = 0, count = 0;

    /* 按物理行号逐行检查，报第一条碰到的错误 */
    while (cursor && *cursor && !result) {
        const char *line;
        size_t len;
        char *pattern;
        int colour, flags;

        next_line(&cursor, &line, &len);
        lineno++;
        if (blank_line(line, len))
            continue;
        if (!parse_line_n(line, len, &pattern, &colour, &flags,
                          errbuf, sizeof(errbuf))) {
            result = dupprintf("第 %d 行：%s", lineno, errbuf);
            break;
        }
        if (flags & CN_HL_F_REGEX) {
#ifdef CN_HIGHLIGHT_PCRE2
            pcre2_code *code = NULL;

            if (!cn_hl_compile(pattern, flags, &code, errbuf,
                               sizeof(errbuf))) {
                sfree(pattern);
                result = dupprintf("第 %d 行：正则无法编译：%s",
                                   lineno, errbuf);
                break;
            }
            pcre2_code_free(code);
#else
            result = dupprintf(
                "第 %d 行：此版本未包含正则支持，无法使用正则规则",
                lineno);
            sfree(pattern);
            break;
#endif
        }
        sfree(pattern);
        count++;
    }
    if (!result && count > CN_HL_MAX_RULES)
        result = dupprintf("规则不能超过 %d 条（当前 %d 条）",
                           CN_HL_MAX_RULES, count);
    return result;
}

/*
 * cn: 规则文本的按行编辑，给配置面板用（2026-12-05）。接口语义见头文件。
 *
 * 做法都是「拆成物理行、改其中一行或挪动一行、再拼回」，所以这里不放
 * 在匹配的热路径上，每次调用重新拆一遍也没有关系（规则最多 255 条）。
 */
struct rule_lines {
    char **v;
    int n;
    size_t cap;
};

static void rules_add(struct rule_lines *ls, char *line)
{
    sgrowarray(ls->v, ls->cap, ls->n + 1);
    ls->v[ls->n++] = line;
}

static void rules_split(struct rule_lines *ls, const char *rules)
{
    const char *cursor = rules, *line;
    size_t len;

    ls->v = NULL;
    ls->n = 0;
    ls->cap = 0;
    while (cursor && *cursor) {
        next_line(&cursor, &line, &len);
        rules_add(ls, cn_hl_dupn(line, len));
    }
}

static void rules_free(struct rule_lines *ls)
{
    int i;

    for (i = 0; i < ls->n; i++)
        sfree(ls->v[i]);
    sfree(ls->v);
}

/* 拼回规则文本：每行后面一个换行符 */
static char *rules_join(const struct rule_lines *ls)
{
    char *out, *p;
    size_t len = 1;
    int i;

    for (i = 0; i < ls->n; i++)
        len += strlen(ls->v[i]) + 1;
    p = out = snewn(len, char);
    for (i = 0; i < ls->n; i++) {
        size_t l = strlen(ls->v[i]);

        memcpy(p, ls->v[i], l);
        p += l;
        *p++ = '\n';
    }
    *p = '\0';
    return out;
}

/* 第 line 行（从 1 数）是否存在 */
static bool rule_exists(const struct rule_lines *ls, int line)
{
    return line >= 1 && line <= ls->n;
}

/*
 * ls->v[i] 是第 i+1 行。forward 时找行号大于 from 的第一条非空行，
 * 否则找行号小于 from 的最后一条非空行；找不到返回 0。
 */
static int rules_neighbour(const struct rule_lines *ls, int from,
                           bool forward)
{
    int i;

    if (forward) {
        for (i = from; i < ls->n; i++)
            if (!blank_line(ls->v[i], strlen(ls->v[i])))
                return i + 1;
    } else {
        for (i = from - 2; i >= 0; i--)
            if (!blank_line(ls->v[i], strlen(ls->v[i])))
                return i + 1;
    }
    return 0;
}

/* rules 为 NULL 时当空串，免得每个函数都判一次 */
static const char *rules_or_empty(const char *rules)
{
    return rules ? rules : "";
}

int cn_hl_rules_lines(const char *rules)
{
    struct rule_lines ls;
    int n;

    rules_split(&ls, rules_or_empty(rules));
    n = ls.n;
    rules_free(&ls);
    return n;
}

char *cn_hl_rules_get(const char *rules, int line)
{
    struct rule_lines ls;
    char *out = NULL;

    rules_split(&ls, rules_or_empty(rules));
    if (rule_exists(&ls, line))
        out = dupstr(ls.v[line - 1]);
    rules_free(&ls);
    return out;
}

char *cn_hl_rules_add(const char *rules, const char *text)
{
    struct rule_lines ls;
    char *out;

    rules_split(&ls, rules_or_empty(rules));
    rules_add(&ls, dupstr(text));
    out = rules_join(&ls);
    rules_free(&ls);
    return out;
}

char *cn_hl_rules_replace(const char *rules, int line, const char *text)
{
    struct rule_lines ls;
    char *out;

    rules_split(&ls, rules_or_empty(rules));
    if (rule_exists(&ls, line)) {
        sfree(ls.v[line - 1]);
        ls.v[line - 1] = dupstr(text);
        out = rules_join(&ls);
    } else {
        out = dupstr(rules_or_empty(rules));
    }
    rules_free(&ls);
    return out;
}

char *cn_hl_rules_remove(const char *rules, int line)
{
    struct rule_lines ls;
    char *out;

    rules_split(&ls, rules_or_empty(rules));
    if (rule_exists(&ls, line)) {
        sfree(ls.v[line - 1]);
        memmove(&ls.v[line - 1], &ls.v[line],
                (ls.n - line) * sizeof(char *));
        ls.n--;
        out = rules_join(&ls);
    } else {
        out = dupstr(rules_or_empty(rules));
    }
    rules_free(&ls);
    return out;
}

char *cn_hl_rules_move(const char *rules, int line, bool up)
{
    struct rule_lines ls;
    char *out, *tmp;
    int other = 0;

    rules_split(&ls, rules_or_empty(rules));
    if (rule_exists(&ls, line))
        other = rules_neighbour(&ls, line, !up);
    if (!other) {
        out = dupstr(rules_or_empty(rules));
    } else {
        tmp = ls.v[line - 1];
        ls.v[line - 1] = ls.v[other - 1];
        ls.v[other - 1] = tmp;
        out = rules_join(&ls);
    }
    rules_free(&ls);
    return out;
}

int cn_hl_rules_neighbour(const char *rules, int from, bool forward)
{
    struct rule_lines ls;
    int line;

    rules_split(&ls, rules_or_empty(rules));
    line = rules_neighbour(&ls, from, forward);
    rules_free(&ls);
    return line;
}

/*
 * 与 cn_highlight_validate 同一口径：能解析的行才算。只有空白字符的行
 * 缺了颜色与标志位两个数字字段，解析必然失败，自然不会被计入。
 */
int cn_hl_rules_count(const char *rules)
{
    const char *cursor = rules_or_empty(rules), *line;
    size_t len;
    int n = 0;

    while (*cursor) {
        next_line(&cursor, &line, &len);
        if (parse_line_n(line, len, NULL, NULL, NULL, NULL, 0))
            n++;
    }
    return n;
}
