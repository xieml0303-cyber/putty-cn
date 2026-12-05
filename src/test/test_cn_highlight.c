/*
 * cn: cn-highlight 的单元测试。规则与文本都是匿名的示例，IP 地址用
 * RFC 5737 的文档专用段（192.0.2.0/24、198.51.100.0/24）。
 *
 * 写 UTF-8 字面量时注意：\x 转义会把后面所有十六进制数字都吃进去，
 * 所以 "\x80down" 是错的（d 被并进转义），相邻处一律拆成两个
 * 字面量再拼接。
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "putty.h"

#include "cn-highlight.h"

/* 链接进来的工具库会引用这些前端符号，测试程序自己给出桩实现
 * （与 test_cn_moba_palette.c 的做法一致） */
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

const char *const appname = "test_cn_highlight";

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

static double now_sec(void)
{
#ifdef _WIN32
    LARGE_INTEGER freq, now;

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

/* 用规则文本建匹配器并匹配一行，hit 至少 strlen(text) 个元素 */
static void run_match(const char *rules, const char *text, cn_hl_hit *hit)
{
    cn_highlight *hl = cn_highlight_create(rules);

    memset(hit, 0xCC, strlen(text));
    cn_highlight_match(hl, (const unsigned char *)text,
                       (int)strlen(text), hit);
    cn_highlight_free(hl);
}

/*
 * 期望命中图：每个文本字节一格，写规则序号的十六进制数字或 '.'（未命中）。
 * 测试先按区间标出期望命中的字节，再与实际的 hit[] 逐格比较，所以没有
 * 标到的位置一旦命中也会被抓出来。比对的规则序号都在 1 到 15 之间。
 */
struct hitmap {
    char *want;
    int len;
};

static char hexdigit(int v)
{ return "0123456789ABCDEF"[v & 0xF]; }

static void map_init(struct hitmap *m, const char *text)
{
    m->len = (int)strlen(text);
    m->want = snewn(m->len + 1, char);
    memset(m->want, '.', m->len);
    m->want[m->len] = '\0';
}

/* 把 sub 在 text 里第 nth 次出现（从 0 数）的字节标成规则 rule */
static void map_span(struct hitmap *m, const char *text, const char *sub,
                     int nth, int rule)
{
    const char *p = text - 1;
    int k;

    for (k = 0; k <= nth; k++) {
        p = strstr(p + 1, sub);
        if (!p)
            break;
    }
    if (!p) {
        fprintf(stderr, "FAIL: test bug: no occurrence #%d of \"%s\"\n",
                nth, sub);
        nfails++;
        return;
    }
    for (k = 0; sub[k]; k++)
        m->want[(int)(p - text) + k] = hexdigit(rule);
}

static void map_check(struct hitmap *m, const char *what,
                      const cn_hl_hit *hit)
{
    char *got = snewn(m->len + 1, char);
    int i;

    for (i = 0; i < m->len; i++)
        got[i] = hit[i] ? hexdigit(hit[i]) : '.';
    got[m->len] = '\0';
    if (strcmp(got, m->want) != 0) {
        nfails++;
        fprintf(stderr, "FAIL %s: hit map mismatch\n  want: %s\n  got:  %s\n",
                what, m->want, got);
    }
    sfree(got);
    sfree(m->want);
}

/* 取规则文本里第 n 行（从 0 数，不含换行符），返回新分配的副本 */
static char *nth_line(const char *rules, int n)
{
    const char *p = rules, *q;
    int len;

    while (n > 0 && *p) {
        p = strchr(p, '\n');
        if (!p) {
            p = rules + strlen(rules);
            break;
        }
        p++;
        n--;
    }
    q = strchr(p, '\n');
    len = (int)(q ? q - p : strlen(p));
    return dupprintf("%.*s", len, p);
}

static bool has_non_ascii(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s >= 0x80)
            return true;
    return false;
}

/*
 * 生成 count 条各不相同的合法关键词规则（k000、k001……），返回新分配的
 * 文本。这些规则都是 4 个字节，互不为子串，探测其中某一条时不会被
 * 别的规则抢先命中。
 */
static char *make_rules(int count)
{
    char *rules = snewn((size_t)count * 16 + 1, char);
    int i;

    rules[0] = '\0';
    for (i = 0; i < count; i++)
        sprintf(rules + strlen(rules), "k%03d\t1\t0\n", i);
    return rules;
}

/* 1-4：关键词规则——整词、大小写、不设整词、前后空格、不重叠 */
static void test_keyword(void)
{
    /* 链路up状态 */
    static const char t2[] =
        "\xe9\x93\xbe\xe8\xb7\xaf" "up" "\xe7\x8a\xb6\xe6\x80\x81";
    /* 一个错误两个 */
    static const char t5[] =
        "\xe4\xb8\x80\xe4\xb8\xaa" "\xe9\x94\x99\xe8\xaf\xaf"
        "\xe4\xb8\xa4\xe4\xb8\xaa";
    static const char t1[] = "up up(s) backup UP xup up_1";
    static const char t3[] = "up UP";
    static const char t4[] = "shutdown down";
    cn_hl_hit hit[128];
    struct hitmap m;
    cn_highlight *hl;
    unsigned char copy[sizeof(t1)];

    CHECK(strlen(t2) == 14 && strlen(t5) == 18);

    /* 1. 整词、不区分大小写 */
    hl = cn_highlight_create("up\t2\t4");
    CHECK(cn_highlight_count(hl) == 1);
    memcpy(copy, t1, sizeof(t1));
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)t1, (int)strlen(t1), hit);
    CHECK(memcmp(copy, t1, sizeof(t1)) == 0);    /* 文本没被改动 */
    map_init(&m, t1);
    map_span(&m, t1, "up", 0, 1);                /* 行首 */
    map_span(&m, t1, "up", 1, 1);                /* up(s)：括号不算单词字符 */
    map_span(&m, t1, "UP", 0, 1);                /* 不区分大小写 */
    /* backup、xup、up_1 里的 up 都不命中，由逐格比较保证 */
    map_check(&m, "keyword whole word, caseless", hit);

    /* 2. 命中区间前面是汉字：汉字的每个字节都不是单词字符 */
    memset(hit, 0xCC, sizeof(t2));
    cn_highlight_match(hl, (const unsigned char *)t2, (int)strlen(t2), hit);
    map_init(&m, t2);
    map_span(&m, t2, "up", 0, 1);
    map_check(&m, "keyword after CJK", hit);

    /* 行尾与标点之后的整词 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)"go up", 5, hit);
    CHECK(hit[3] == 1 && hit[4] == 1 && hit[5] == 0xCC);
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)"up,", 3, hit);
    CHECK(hit[0] == 1 && hit[1] == 1 && hit[2] == 0);

    /* 模式比行长：不崩、不命中 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)"u", 1, hit);
    CHECK(hit[0] == 0);

    /* 大小写两个方向：规则写大写或混合，文本是别的写法 */
    cn_highlight_free(hl);
    hl = cn_highlight_create("UP\t1\t4\nErRoR\t2\t4");
    CHECK(cn_highlight_count(hl) == 2);
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)"Up error ERROR up", 17,
                       hit);
    map_init(&m, "Up error ERROR up");
    map_span(&m, "Up error ERROR up", "Up", 0, 1);
    map_span(&m, "Up error ERROR up", "up", 0, 1);  /* 结尾的小写 up */
    map_span(&m, "Up error ERROR up", "error", 0, 2);
    map_span(&m, "Up error ERROR up", "ERROR", 0, 2);
    map_check(&m, "keyword case folding both ways", hit);

    /* 匹配内容首尾的空格属于匹配内容 */
    cn_highlight_free(hl);
    hl = cn_highlight_create(" up \t1\t0");
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)"go up now, up", 13, hit);
    map_init(&m, "go up now, up");
    map_span(&m, "go up now, up", " up ", 0, 1);
    map_check(&m, "keyword keeps surrounding spaces", hit);

    /* 不重叠：从命中区间末尾继续找；后面那条规则填剩下的 */
    cn_highlight_free(hl);
    hl = cn_highlight_create("aa\t1\t0\na\t2\t0");
    CHECK(cn_highlight_count(hl) == 2);
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)"aaaaa", 5, hit);
    CHECK(hit[0] == 1 && hit[1] == 1 && hit[2] == 1 && hit[3] == 1 &&
          hit[4] == 2);

    /* 含汉字的关键词；汉字前后允许整词命中 */
    cn_highlight_free(hl);
    hl = cn_highlight_create("\xe9\x94\x99\xe8\xaf\xaf" "\t1\t4");
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)t5, (int)strlen(t5), hit);
    map_init(&m, t5);
    map_span(&m, t5, "\xe9\x94\x99\xe8\xaf\xaf", 0, 1);
    map_check(&m, "CJK keyword with whole-word flag", hit);
    cn_highlight_free(hl);

    /* 3. 区分大小写：只有小写命中 */
    memset(hit, 0xCC, sizeof(t3));
    run_match("up\t2\t6", t3, hit);
    map_init(&m, t3);
    map_span(&m, t3, "up", 0, 1);
    map_check(&m, "keyword case-sensitive", hit);
    memset(hit, 0xCC, sizeof(hit));
    run_match("Up\t1\t6", "Up up UP", hit);
    map_init(&m, "Up up UP");
    map_span(&m, "Up up UP", "Up", 0, 1);
    map_check(&m, "keyword case-sensitive mixed rule", hit);

    /* 4. 不设整词：任何出现位置都算 */
    memset(hit, 0xCC, sizeof(t4));
    run_match("down\t1\t0", t4, hit);
    map_init(&m, t4);
    map_span(&m, t4, "down", 0, 1);
    map_span(&m, t4, "down", 1, 1);
    map_check(&m, "keyword substring", hit);
}

/* 5-6：正则规则 */
static void test_regex(void)
{
    static const char t5[] =
        "src 192.0.2.1/32 and 198.51.100.4 x1.2.3.4 999.1.1.1";
    static const char t6[] = "Error ERROR err";
    /* aa无 错误bb错误（中间夹一个合法的三字节汉字与空格） */
    static const char tc[] =
        "aa" "\xe6\x97\xa0" " " "\xe9\x94\x99\xe8\xaf\xaf"
        "bb" "\xe9\x94\x99\xe8\xaf\xaf";
    cn_hl_hit hit[128];
    struct hitmap m;
    char *ipv4 = nth_line(CN_HL_DEFAULT_RULES, 5);   /* 第 6 行 */

    CHECK(strlen(tc) == 2 + 3 + 1 + 6 + 2 + 6);

#ifdef CN_HIGHLIGHT_PCRE2
    cn_highlight *hl;

    /* 5. 默认规则里的 IPv4 正则 */
    CHECK(strstr(ipv4, "\\d{1,3}") != NULL);       /* 取到的是那一行 */
    memset(hit, 0xCC, sizeof(t5));
    run_match(ipv4, t5, hit);
    map_init(&m, t5);
    map_span(&m, t5, "192.0.2.1/32", 0, 1);
    map_span(&m, t5, "198.51.100.4", 0, 1);
    map_span(&m, t5, "999.1.1.1", 0, 1);           /* 不校验数值范围 */
    /* x1.2.3.4 不命中（前面是字母） */
    map_check(&m, "regex ipv4", hit);

    /* 6. 正则默认不区分大小写 */
    memset(hit, 0xCC, sizeof(t6));
    run_match("(?<![A-Za-z0-9_])error(?![A-Za-z0-9_])\t9\t1", t6, hit);
    map_init(&m, t6);
    map_span(&m, t6, "Error", 0, 1);
    map_span(&m, t6, "ERROR", 0, 1);
    map_check(&m, "regex caseless by default", hit);

    /* 正则 + 区分大小写 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("error\t9\t3", "Error error", hit);
    map_init(&m, "Error error");
    map_span(&m, "Error error", "error", 0, 1);
    map_check(&m, "regex case-sensitive", hit);

    /* 正则 + 整词：整词判断不通过的这次出现作废，继续找下一个 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("err\t9\t5", "err error err,x", hit);
    map_init(&m, "err error err,x");
    map_span(&m, "err error err,x", "err", 0, 1);
    map_span(&m, "err error err,x", "err", 2, 1);
    map_check(&m, "regex whole-word flag", hit);

    /* 一行里的多个命中互不重叠 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("\\d+\t1\t1", "a1b22c333", hit);
    map_init(&m, "a1b22c333");
    map_span(&m, "a1b22c333", "1", 0, 1);
    map_span(&m, "a1b22c333", "22", 0, 1);
    map_span(&m, "a1b22c333", "333", 0, 1);
    map_check(&m, "regex several matches", hit);

    /* 带捕获组：偏移量数组按模式分配，取的是整体匹配 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("(foo)\t1\t1", "foofoo", hit);
    map_init(&m, "foofoo");
    map_span(&m, "foofoo", "foo", 0, 1);
    map_span(&m, "foofoo", "foo", 1, 1);
    map_check(&m, "regex with capture group", hit);

    /* 可空的模式：空匹配不写入、不死循环；之后的非空命中照常 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("x*\t1\t1", "abc", hit);
    map_init(&m, "abc");
    map_check(&m, "regex empty matches only", hit);
    memset(hit, 0xCC, sizeof(hit));
    run_match("a*\t1\t1", "banana", hit);
    map_init(&m, "banana");
    map_span(&m, "banana", "a", 0, 1);
    map_span(&m, "banana", "a", 1, 1);
    map_span(&m, "banana", "a", 2, 1);
    map_check(&m, "regex nullable pattern", hit);
    /* 行首的空匹配之后紧跟一个非空命中：起点前进不会跳过它 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("b*a*\t1\t1", "aa", hit);
    CHECK(hit[0] == 1 && hit[1] == 1 && hit[2] == 0xCC);

    /* 汉字文本上的正则 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("\xe9\x94\x99\xe8\xaf\xaf" "\t1\t1", tc, hit);
    map_init(&m, tc);
    map_span(&m, tc, "\xe9\x94\x99\xe8\xaf\xaf", 0, 1);
    map_span(&m, tc, "\xe9\x94\x99\xe8\xaf\xaf", 1, 1);
    map_check(&m, "regex on CJK text", hit);

    /* \C 被 NEVER_BACKSLASH_C 禁掉：这条规则编译失败、被跳过 */
    hl = cn_highlight_create("x\\C\t1\t1\nup\t2\t4");
    CHECK(cn_highlight_count(hl) == 1);
    CHECK(cn_highlight_colour(hl, 1) == 2);
    cn_highlight_free(hl);
#endif

    /* 首个地址 192.0.2.1/32 占 12 个字节（位置 4 到 15），有 PCRE2 时
     * 命中，没有时不命中 */
    memset(hit, 0xCC, sizeof(t5));
    run_match(ipv4, t5, hit);
#ifdef CN_HIGHLIGHT_PCRE2
    CHECK(hit[4] == 1 && hit[15] == 1 && hit[16] == 0);
#else
    CHECK(hit[4] == 0 && hit[16] == 0xCC);
#endif
    sfree(ipv4);
}

/*
 * 7：先命中的规则优先，后面的不覆盖。
 *
 * 规则 A（shutdown，整词）在前、B（down，子串）在后时，shutdown 的 8 个
 * 字节全归 A。顺序对调后 B 先命中后 4 个字节，A 只能标出前 4 个——
 * 所以对调后不是「全部换成另一个序号」，而是前后两段分属两条规则。
 */
static void test_priority(void)
{
    static const char sd[] = "shutdown";
    cn_hl_hit hit[32];
    int i;

    CHECK(sizeof(sd) - 1 == 8);

    memset(hit, 0xCC, sizeof(hit));
    run_match("shutdown\t9\t4\ndown\t1\t0", sd, hit);
    for (i = 0; i < 8; i++)
        CHECK(hit[i] == 1);
    CHECK(hit[8] == 0xCC);                         /* 没有多写 */

    memset(hit, 0xCC, sizeof(hit));
    run_match("down\t1\t0\nshutdown\t9\t4", sd, hit);
    for (i = 0; i < 4; i++)
        CHECK(hit[i] == 2);
    for (i = 4; i < 8; i++)
        CHECK(hit[i] == 1);
    CHECK(hit[8] == 0xCC);

    /* 同一对规则、文本后面还有别的词：没有规则命中的字节保持 0 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("down\t1\t0\nshutdown\t9\t4", "shutdown again", hit);
    for (i = 0; i < 4; i++)
        CHECK(hit[i] == 2);
    for (i = 4; i < 8; i++)
        CHECK(hit[i] == 1);
    for (i = 8; i < 14; i++)
        CHECK(hit[i] == 0);
    CHECK(hit[14] == 0xCC);

#ifdef CN_HIGHLIGHT_PCRE2
    /* 关键词在前、正则在后，与反过来 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("down\t1\t0\nsh.*\t9\t1", sd, hit);
    for (i = 0; i < 4; i++)
        CHECK(hit[i] == 2);
    for (i = 4; i < 8; i++)
        CHECK(hit[i] == 1);
    memset(hit, 0xCC, sizeof(hit));
    run_match("sh.*\t9\t1\ndown\t1\t0", sd, hit);
    for (i = 0; i < 8; i++)
        CHECK(hit[i] == 1);
    /* 关键词先命中中间一段，正则只能标出没有被占的前后字节 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("ut\t1\t0\nsh.*n\t9\t1", sd, hit);
    CHECK(hit[0] == 2 && hit[1] == 2);            /* sh */
    CHECK(hit[2] == 1 && hit[3] == 1);            /* ut */
    CHECK(hit[4] == 2 && hit[5] == 2 && hit[6] == 2 && hit[7] == 2);
#endif
}

/* 8：默认规则整体 */
static void test_default_rules(void)
{
    static const char r1[] =
        "Vlanif1                             192.0.2.1/32        up"
        "         up";
    static const char r2[] = "MEth0/0/1 unassigned";
    static const char r3[] = "GigabitEthernet0/0/1 down";
    static const char r4[] = "shutdown";
    static const char r5[] = "up(s)";
    static const char r6[] = "interface Vlanif10";
    static const char r7[] = "Info: The max number of VTY users is 5.";
    static const char r8[] = "undo info-center enable";
    static const char r9[] = "#";
    static const char r10[] = "CORE#";
    static const char r11[] = "INFO: test";
    static const char r12[] = "description TO-TEST";
    cn_hl_hit hit[128];
    struct hitmap m;
    cn_highlight *hl;

    CHECK(cn_highlight_validate(CN_HL_DEFAULT_RULES) == NULL);
    hl = cn_highlight_create(CN_HL_DEFAULT_RULES);
#ifdef CN_HIGHLIGHT_PCRE2
    CHECK(cn_highlight_count(hl) == 11);
#else
    /* 没有 PCRE2 时只有 down、up、#、description 四条关键词规则生效 */
    CHECK(cn_highlight_count(hl) == 4);
#endif

    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r1, (int)strlen(r1), hit);
    map_init(&m, r1);
#ifdef CN_HIGHLIGHT_PCRE2
    map_span(&m, r1, "Vlanif1", 0, 8);
    map_span(&m, r1, "192.0.2.1/32", 0, 6);
#endif
    map_span(&m, r1, "up", 0, 2);
    map_span(&m, r1, "up", 1, 2);
    map_check(&m, "default: vlanif line", hit);

    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r2, (int)strlen(r2), hit);
    map_init(&m, r2);
#ifdef CN_HIGHLIGHT_PCRE2
    map_span(&m, r2, "MEth0/0/1", 0, 8);           /* 从 M 开始整段 */
    map_span(&m, r2, "unassigned", 0, 4);
#endif
    map_check(&m, "default: meth line", hit);
#ifdef CN_HIGHLIGHT_PCRE2
    CHECK(hit[0] == 8 && hit[8] == 8);            /* M 与最后的 1 */
#endif

    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r3, (int)strlen(r3), hit);
    map_init(&m, r3);
#ifdef CN_HIGHLIGHT_PCRE2
    map_span(&m, r3, "GigabitEthernet0/0/1", 0, 8);
#endif
    map_span(&m, r3, "down", 0, 1);
    map_check(&m, "default: gigabit line", hit);

    /* shutdown 整段是第 3 条，不是第 1 条：down 的整词判断不通过 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r4, (int)strlen(r4), hit);
    map_init(&m, r4);
#ifdef CN_HIGHLIGHT_PCRE2
    map_span(&m, r4, "shutdown", 0, 3);
#endif
    map_check(&m, "default: shutdown", hit);

    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r5, (int)strlen(r5), hit);
    map_init(&m, r5);
    map_span(&m, r5, "up", 0, 2);
    map_check(&m, "default: up(s)", hit);

    /* interface 与接口名连成一段，同属第 8 条 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r6, (int)strlen(r6), hit);
    map_init(&m, r6);
#ifdef CN_HIGHLIGHT_PCRE2
    map_span(&m, r6, "interface Vlanif10", 0, 8);
#endif
    map_check(&m, "default: interface line", hit);
#ifdef CN_HIGHLIGHT_PCRE2
    CHECK(hit[0] == 8 && hit[(int)strlen(r6) - 1] == 8);
#endif

    /* Info 只匹配后面跟冒号的日志前缀（第 9 条），整词不区分大小写 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r7, (int)strlen(r7), hit);
    map_init(&m, r7);
#ifdef CN_HIGHLIGHT_PCRE2
    map_span(&m, r7, "Info", 0, 9);
#endif
    map_check(&m, "default: Info line", hit);
#ifdef CN_HIGHLIGHT_PCRE2
    CHECK(hit[0] == 9 && hit[4] == 0);            /* 冒号不着色 */

    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r11, (int)strlen(r11),
                       hit);
    map_init(&m, r11);
    map_span(&m, r11, "INFO", 0, 9);
    map_check(&m, "default: INFO line", hit);
#endif

    /* info-center 后面不是冒号，不命中 Info 规则 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r8, (int)strlen(r8), hit);
    map_init(&m, r8);
    map_check(&m, "default: info-center line", hit);

    /* 单独一行的 # 命中第 10 条；紧贴字母的 # 不算整词 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r9, (int)strlen(r9), hit);
    map_init(&m, r9);
    map_span(&m, r9, "#", 0, 10);
    map_check(&m, "default: hash line", hit);

    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r10, (int)strlen(r10),
                       hit);
    map_init(&m, r10);
    map_check(&m, "default: CORE# line", hit);

    /* description 关键词（第 11 条），整词、不区分大小写 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)r12, (int)strlen(r12),
                       hit);
    map_init(&m, r12);
    map_span(&m, r12, "description", 0, 11);
    map_check(&m, "default: description line", hit);

    /*
     * 颜色取粗体色档（8-15），并且每条都带加粗。cn9.0.074 之前取普通
     * 色档，在深色背景上偏暗；cn9.0.075 之前不加粗。cn9.0.076 起接口
     * 规则连前面的 interface 一起匹配；cn9.0.077 起接口名改用扩展色
     * 105（比粗体蓝 12 亮一档）；cn9.0.078 起追加 Info（第 9 条）、#
     * （第 10 条）、description（第 11 条）三条规则。历史文本留在
     * CN_HL_DEFAULT_RULES_V073 / V074 / V075 / V076 / V077 里，只作加载
     * 配置时的迁移依据（settings.c）。V077 与更早版本都是 8 条。
     */
    CHECK(cn_highlight_colour(hl, 1) == 9);
    CHECK(cn_highlight_flags(hl, 1) == (4 | CN_HL_F_BOLD));
    CHECK(cn_highlight_colour(hl, 2) == 10);
    CHECK(cn_highlight_flags(hl, 2) == (4 | CN_HL_F_BOLD));
#ifdef CN_HIGHLIGHT_PCRE2
    CHECK(cn_highlight_count(hl) == 11);
    CHECK(cn_highlight_colour(hl, 9) == 123);
    CHECK(cn_highlight_flags(hl, 9) == CN_HL_F_REGEX);
    CHECK(cn_highlight_colour(hl, 10) == 245);
    CHECK(cn_highlight_flags(hl, 10) == CN_HL_F_WORD);
    CHECK(cn_highlight_colour(hl, 11) == 123);
    CHECK(cn_highlight_flags(hl, 11) == CN_HL_F_WORD);
#endif
    {
        static const int oldc[8] = { 1, 2, 9, 3, 10, 5, 13, 4 };
        static const int v075c[8] = { 9, 10, 9, 11, 10, 13, 14, 12 };
        static const int curc[8] = { 9, 10, 9, 11, 10, 13, 14, 105 };
        int i;

        CHECK(cn_highlight_validate(CN_HL_DEFAULT_RULES_V073) == NULL);
        CHECK(cn_hl_rules_lines(CN_HL_DEFAULT_RULES_V073) == 8);
        CHECK(cn_hl_rules_lines(CN_HL_DEFAULT_RULES) == 11);
        CHECK(strcmp(CN_HL_DEFAULT_RULES, CN_HL_DEFAULT_RULES_V073) != 0);
        CHECK(cn_highlight_validate(CN_HL_DEFAULT_RULES_V074) == NULL);
        CHECK(cn_hl_rules_lines(CN_HL_DEFAULT_RULES_V074) == 8);
        CHECK(strcmp(CN_HL_DEFAULT_RULES, CN_HL_DEFAULT_RULES_V074) != 0);
        CHECK(strcmp(CN_HL_DEFAULT_RULES_V074,
                     CN_HL_DEFAULT_RULES_V073) != 0);
        CHECK(cn_highlight_validate(CN_HL_DEFAULT_RULES_V075) == NULL);
        CHECK(cn_hl_rules_lines(CN_HL_DEFAULT_RULES_V075) == 8);
        CHECK(strcmp(CN_HL_DEFAULT_RULES, CN_HL_DEFAULT_RULES_V075) != 0);
        CHECK(strcmp(CN_HL_DEFAULT_RULES_V075,
                     CN_HL_DEFAULT_RULES_V074) != 0);
        CHECK(cn_highlight_validate(CN_HL_DEFAULT_RULES_V076) == NULL);
        CHECK(cn_hl_rules_lines(CN_HL_DEFAULT_RULES_V076) == 8);
        CHECK(strcmp(CN_HL_DEFAULT_RULES, CN_HL_DEFAULT_RULES_V076) != 0);
        CHECK(strcmp(CN_HL_DEFAULT_RULES_V076,
                     CN_HL_DEFAULT_RULES_V075) != 0);
        CHECK(cn_highlight_validate(CN_HL_DEFAULT_RULES_V077) == NULL);
        CHECK(cn_hl_rules_lines(CN_HL_DEFAULT_RULES_V077) == 8);
        CHECK(strcmp(CN_HL_DEFAULT_RULES, CN_HL_DEFAULT_RULES_V077) != 0);
        CHECK(strcmp(CN_HL_DEFAULT_RULES_V077,
                     CN_HL_DEFAULT_RULES_V076) != 0);
        /* V075 与 V073 相比：匹配内容相同，只多一个加粗位 */
        for (i = 0; i < 8; i++) {
            char *a = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V075, i + 1);
            char *b = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V073, i + 1);
            char *pa, *pb;
            int ca, cb, fa, fb;

            CHECK(cn_hl_parse_line(a, &pa, &ca, &fa, NULL, 0));
            CHECK(cn_hl_parse_line(b, &pb, &cb, &fb, NULL, 0));
            CHECK(strcmp(pa, pb) == 0);
            CHECK(fa == (fb | CN_HL_F_BOLD));
            CHECK(ca == v075c[i]);
            CHECK(cb == oldc[i]);
#ifdef CN_HIGHLIGHT_PCRE2
            CHECK(cn_highlight_colour(hl, i + 1) == curc[i]);
            CHECK(cn_highlight_flags(hl, i + 1) == fa);
#endif
            sfree(pa);
            sfree(pb);
            sfree(a);
            sfree(b);
        }

        /* V075 与 cn9.0.074 相比只多了加粗位：颜色相同，标志位多一个 8 */
        for (i = 0; i < 8; i++) {
            char *a = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V075, i + 1);
            char *b = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V074, i + 1);
            char *pa, *pb;
            int ca, cb, fa, fb;

            CHECK(cn_hl_parse_line(a, &pa, &ca, &fa, NULL, 0));
            CHECK(cn_hl_parse_line(b, &pb, &cb, &fb, NULL, 0));
            CHECK(strcmp(pa, pb) == 0);
            CHECK(ca == cb);
            CHECK(fa == (fb | CN_HL_F_BOLD));
            CHECK((fa & CN_HL_F_BOLD) != 0);
            sfree(pa);
            sfree(pb);
            sfree(a);
            sfree(b);
        }

        /*
         * V076 与 V075 相比：颜色、标志位全同。前 7 条匹配内容相同，
         * 第 8 条（接口规则）多了可选的 interface 前缀。
         */
        for (i = 0; i < 8; i++) {
            char *a = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V076, i + 1);
            char *b = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V075, i + 1);
            char *pa, *pb;
            int ca, cb, fa, fb;

            CHECK(cn_hl_parse_line(a, &pa, &ca, &fa, NULL, 0));
            CHECK(cn_hl_parse_line(b, &pb, &cb, &fb, NULL, 0));
            CHECK(ca == cb);
            CHECK(fa == fb);
            if (i == 7) {
                CHECK(strcmp(pa, pb) != 0);
                CHECK(strstr(pa, "interface") != NULL);
                CHECK(strstr(pb, "interface") == NULL);
            } else {
                CHECK(strcmp(pa, pb) == 0);
            }
            sfree(pa);
            sfree(pb);
            sfree(a);
            sfree(b);
        }

        /*
         * 当前版本与 V076 相比：匹配内容、标志位全同，只有第 8 条
         * （接口名）的颜色从粗体蓝 12 换成扩展色 105。
         */
        for (i = 0; i < 8; i++) {
            char *a = cn_hl_rules_get(CN_HL_DEFAULT_RULES, i + 1);
            char *b = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V076, i + 1);
            char *pa, *pb;
            int ca, cb, fa, fb;

            CHECK(cn_hl_parse_line(a, &pa, &ca, &fa, NULL, 0));
            CHECK(cn_hl_parse_line(b, &pb, &cb, &fb, NULL, 0));
            CHECK(strcmp(pa, pb) == 0);
            CHECK(fa == fb);
            CHECK(ca == curc[i]);
            CHECK(cb == v075c[i]);
            if (i == 7)
                CHECK(ca != cb);
            else
                CHECK(ca == cb);
            sfree(pa);
            sfree(pb);
            sfree(a);
            sfree(b);
        }

        /* V077 与 V076 相比只有第 8 条颜色从 12 换成 105 */
        for (i = 0; i < 8; i++) {
            char *a = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V077, i + 1);
            char *b = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V076, i + 1);
            char *pa, *pb;
            int ca, cb, fa, fb;

            CHECK(cn_hl_parse_line(a, &pa, &ca, &fa, NULL, 0));
            CHECK(cn_hl_parse_line(b, &pb, &cb, &fb, NULL, 0));
            CHECK(strcmp(pa, pb) == 0);
            CHECK(fa == fb);
            if (i == 7)
                CHECK(ca != cb);
            else
                CHECK(ca == cb);
            sfree(pa);
            sfree(pb);
            sfree(a);
            sfree(b);
        }

        /* 当前版本的前 8 条与 V077 逐行相同，后面追加 Info、#、description */
        for (i = 0; i < 8; i++) {
            char *a = cn_hl_rules_get(CN_HL_DEFAULT_RULES, i + 1);
            char *b = cn_hl_rules_get(CN_HL_DEFAULT_RULES_V077, i + 1);
            char *pa, *pb;
            int ca, cb, fa, fb;

            CHECK(cn_hl_parse_line(a, &pa, &ca, &fa, NULL, 0));
            CHECK(cn_hl_parse_line(b, &pb, &cb, &fb, NULL, 0));
            CHECK(strcmp(pa, pb) == 0);
            CHECK(ca == cb);
            CHECK(fa == fb);
            sfree(pa);
            sfree(pb);
            sfree(a);
            sfree(b);
        }
        {
            char *a = cn_hl_rules_get(CN_HL_DEFAULT_RULES, 9);
            char *b = cn_hl_rules_get(CN_HL_DEFAULT_RULES, 10);
            char *c = cn_hl_rules_get(CN_HL_DEFAULT_RULES, 11);
            char *pa, *pb, *pc;
            int ca, cb, fa, fb;
            int cc, fc;

            CHECK(cn_hl_parse_line(a, &pa, &ca, &fa, NULL, 0));
            CHECK(strstr(pa, "Info(?=:)") != NULL);
            CHECK(ca == 123 && fa == CN_HL_F_REGEX);
            CHECK(cn_hl_parse_line(b, &pb, &cb, &fb, NULL, 0));
            CHECK(strcmp(pb, "#") == 0);
            CHECK(cb == 245 && fb == CN_HL_F_WORD);
            CHECK(cn_hl_parse_line(c, &pc, &cc, &fc, NULL, 0));
            CHECK(strcmp(pc, "description") == 0);
            CHECK(cc == 123 && fc == CN_HL_F_WORD);
            sfree(pa);
            sfree(pb);
            sfree(pc);
            sfree(a);
            sfree(b);
            sfree(c);
        }
    }
    cn_highlight_free(hl);
}

/* 9：UTF-8 文本不会被大小写折叠破坏 */
static void test_utf8(void)
{
    static const char e_acute[] = "\xc3\x89";      /* É */
    static const char e_grave[] = "\xc3\xa9";      /* é */
    static const char t1[] =
        "\xe9\x94\x99\xe8\xaf\xaf" "error";       /* 错误error */
    static const char t2[] = "\xc3\x89" "error";   /* Éerror */
    cn_hl_hit hit[64];
    struct hitmap m;

    CHECK(strlen(t1) == 11 && strlen(t2) == 7);
    memset(hit, 0xCC, sizeof(t1));
    run_match("error\t9\t4", t1, hit);
    map_init(&m, t1);
    map_span(&m, t1, "error", 0, 1);
    map_check(&m, "utf8: CJK before keyword", hit);

    /* É 的两个字节（C3 89）原样比较，不会被当成字母折叠 */
    memset(hit, 0xCC, sizeof(t2));
    run_match("error\t9\t4", t2, hit);
    map_init(&m, t2);
    map_span(&m, t2, "error", 0, 1);
    map_check(&m, "utf8: E-acute before keyword", hit);

    /* 折叠只做 ASCII：É（C3 89）与 é（C3 A9）不相等，两个方向都是 */
    memset(hit, 0xCC, sizeof(hit));
    run_match("\xc3\x89" "\t9\t4", e_acute, hit);
    CHECK(hit[0] == 1 && hit[1] == 1);
    memset(hit, 0xCC, sizeof(hit));
    run_match("\xc3\x89" "\t9\t4", e_grave, hit);
    CHECK(hit[0] == 0 && hit[1] == 0);
    memset(hit, 0xCC, sizeof(hit));
    run_match("\xc3\xa9" "\t9\t4", e_acute, hit);
    CHECK(hit[0] == 0 && hit[1] == 0);
}

/* 10：空与边界 */
static void test_empty_and_bounds(void)
{
    cn_hl_hit hit[8];
    cn_highlight *hl = cn_highlight_create("up\t2\t4");
    cn_highlight *e1 = cn_highlight_create(NULL);
    cn_highlight *e2 = cn_highlight_create("");
    int steps = 0;

    memset(hit, 0x7F, sizeof(hit));
    cn_highlight_match(NULL, (const unsigned char *)"abc", 3, hit);
    CHECK(hit[0] == 0 && hit[1] == 0 && hit[2] == 0 && hit[3] == 0x7F);

    memset(hit, 0x7F, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)"", 0, hit);
    steps++;
    cn_highlight_match(hl, (const unsigned char *)"abc", -1, hit);
    steps++;
    cn_highlight_match(hl, NULL, 3, hit);
    steps++;
    cn_highlight_match(hl, NULL, -1, hit);
    steps++;
    CHECK(hit[0] == 0x7F);                          /* 上面几种都不写 hit */

    cn_highlight_match(hl, (const unsigned char *)"abc", 3, NULL);
    steps++;
    cn_highlight_match(NULL, NULL, 3, NULL);
    steps++;
    cn_highlight_match(NULL, NULL, 0, NULL);
    steps++;
    cn_highlight_match(e1, NULL, 0, NULL);
    steps++;
    CHECK(steps == 8);                              /* 每一步都执行到了，没崩 */

    CHECK(cn_highlight_count(e1) == 0 && cn_highlight_count(e2) == 0);
    CHECK(cn_highlight_count(NULL) == 0);
    memset(hit, 0x7F, sizeof(hit));
    cn_highlight_match(e1, (const unsigned char *)"up up", 5, hit);
    CHECK(hit[0] == 0 && hit[1] == 0 && hit[2] == 0 && hit[3] == 0 &&
          hit[4] == 0 && hit[5] == 0x7F);
    memset(hit, 0x7F, sizeof(hit));
    cn_highlight_match(e2, (const unsigned char *)"up up", 5, hit);
    CHECK(hit[0] == 0 && hit[5] == 0x7F);

    CHECK(cn_highlight_validate(NULL) == NULL);
    CHECK(cn_highlight_validate("") == NULL);
    CHECK(cn_highlight_validate("\n \t\r\n\n") == NULL);
    cn_highlight_free(NULL);
    CHECK(cn_highlight_colour(NULL, 1) == -1);
    CHECK(cn_highlight_flags(NULL, 1) == -1);
    CHECK(cn_highlight_colour(e1, 1) == -1);
    cn_highlight_free(hl);
    cn_highlight_free(e1);
    cn_highlight_free(e2);
}

/* 11：cn_hl_parse_line */
static void test_parse_line(void)
{
    static const char *bad[] = {
        "up\t4",               /* 只有一个制表符 */
        "up",                  /* 没有制表符 */
        "\t1\t1",              /* 匹配内容为空 */
        "up\t-1\t1",           /* 颜色越界 */
        "up\t262\t1",
        "up\tabc\t1",          /* 颜色不是整数 */
        "up\t\t1",             /* 颜色为空 */
        "up\t1 2\t1",          /* 颜色中间有空格 */
        "up\t1\t-1",           /* 标志位越界 */
        "up\t1\t32",
        "up\t1\t100",
        "up\t1\t",             /* 标志位为空 */
        "up\t1\tx",
    };
    static const char *good[] = {
        "up\t 2 \t4",          /* 首尾空格 */
        "up\t2\t 4 ",
        "up\t0\t0",            /* 下界 */
        "up\t261\t31",         /* 上界 */
    };
    char *pattern;
    char *sentinel = (char *)&pattern;
    int colour, flags, i;
    char err[128], *line;

    pattern = NULL;
    colour = flags = -1;
    CHECK(cn_hl_parse_line("up\t2\t4", &pattern, &colour, &flags,
                           err, sizeof(err)));
    CHECK(pattern && strcmp(pattern, "up") == 0);
    CHECK(colour == 2 && flags == 4);
    sfree(pattern);

    /* 不要的输出参数可以传 NULL */
    CHECK(cn_hl_parse_line("up\t2\t4", NULL, NULL, NULL, NULL, 0));

    /* 匹配内容首尾的空白属于匹配内容，不去掉 */
    pattern = NULL;
    CHECK(cn_hl_parse_line(" up \t1\t1", &pattern, &colour, &flags,
                           err, sizeof(err)));
    CHECK(pattern && strcmp(pattern, " up ") == 0);
    sfree(pattern);
    pattern = NULL;
    CHECK(cn_hl_parse_line("  \t1\t1", &pattern, NULL, NULL, err,
                           sizeof(err)));
    CHECK(pattern && strcmp(pattern, "  ") == 0);
    sfree(pattern);

    for (i = 0; i < (int)lenof(good); i++) {
        pattern = NULL;
        colour = flags = -1;
        line = dupstr(good[i]);
        CHECK(cn_hl_parse_line(line, &pattern, &colour, &flags,
                               err, sizeof(err)));
        CHECK(pattern && strcmp(pattern, "up") == 0);
        sfree(pattern);
        sfree(line);
    }

    for (i = 0; i < (int)lenof(bad); i++) {
        char *before;

        pattern = sentinel;
        colour = flags = -1;
        err[0] = '\0';
        line = dupstr(bad[i]);
        before = dupstr(line);
        CHECK(!cn_hl_parse_line(line, &pattern, &colour, &flags,
                                err, sizeof(err)));
        CHECK(pattern == sentinel);                 /* 没有写 *pattern */
        CHECK(colour == -1 && flags == -1);
        CHECK(err[0] != '\0' && has_non_ascii(err));/* 有中文说明 */
        CHECK(strlen(err) < sizeof(err));
        CHECK(strcmp(line, before) == 0);           /* line 没被改动 */
        sfree(line);
        sfree(before);
    }

    /* 说明文字再小的缓冲也以 NUL 结尾 */
    err[0] = 'x'; err[1] = 'y';
    CHECK(!cn_hl_parse_line("bad", NULL, NULL, NULL, err, 1));
    CHECK(err[0] == '\0');
    CHECK(!cn_hl_parse_line("\t1\t1", NULL, NULL, NULL, err, 4));
    CHECK(err[0] != '\0' && err[3] == '\0');

    /* err 传 NULL 时忽略 */
    CHECK(!cn_hl_parse_line("bad", NULL, NULL, NULL, NULL, 0));
    /* line 传 NULL：失败、不崩 */
    pattern = sentinel;
    CHECK(!cn_hl_parse_line(NULL, &pattern, NULL, NULL, err, sizeof(err)));
    CHECK(pattern == sentinel);
}

/* 12：cn_hl_format_line 往返 */
static void test_format_line(void)
{
    char *s, *pattern;
    int colour, flags;
    char err[64];

    s = cn_hl_format_line("up", 2, 4);
    CHECK(s && strcmp(s, "up\t2\t4") == 0);
    sfree(s);

    s = cn_hl_format_line("a\tb\rc\nd", 1, 0);
    CHECK(s && strcmp(s, "a b c d\t1\t0") == 0);
    sfree(s);

    s = cn_hl_format_line("x", 999, 0xFF);
    CHECK(s && strcmp(s, "x\t261\t31") == 0);
    sfree(s);

    s = cn_hl_format_line("x", -5, -1);
    CHECK(s && strcmp(s, "x\t0\t31") == 0);
    sfree(s);

    s = cn_hl_format_line(NULL, 1, 1);
    CHECK(s && strcmp(s, "\t1\t1") == 0);
    sfree(s);

    s = cn_hl_format_line("GigabitEthernet0/0/1", 4, 5);
    CHECK(s && cn_hl_parse_line(s, &pattern, &colour, &flags,
                                err, sizeof(err)));
    CHECK(strcmp(pattern, "GigabitEthernet0/0/1") == 0);
    CHECK(colour == 4 && flags == 5);
    sfree(pattern);
    sfree(s);

    /* 替换掉分隔符之后还能解析回来 */
    s = cn_hl_format_line("a\tb\r\nc", 9, 1);
    CHECK(s && cn_hl_parse_line(s, &pattern, &colour, &flags,
                                err, sizeof(err)));
    CHECK(strcmp(pattern, "a b  c") == 0 && colour == 9 && flags == 1);
    sfree(pattern);
    sfree(s);
}

/* 13：cn_highlight_validate */
static void test_validate(void)
{
    char *v, *rules;
    int i;

    v = cn_highlight_validate("(\t1\t1");
    CHECK(v != NULL);
    if (v) {
        CHECK(strstr(v, "第 1 行") != NULL);
        CHECK(strstr(v, "正则") != NULL);
#ifdef CN_HIGHLIGHT_PCRE2
        CHECK(strstr(v, "缺少结束括号") != NULL);
#endif
        sfree(v);
    }

    v = cn_highlight_validate("x\t999\t0");
    CHECK(v != NULL && strstr(v, "第 1 行") != NULL);
    sfree(v);

    /* 第一行是空行，第二行有错：行号按物理行数 */
    v = cn_highlight_validate("\nx\t999\t0\n");
    CHECK(v != NULL && strstr(v, "第 2 行") != NULL);
    sfree(v);

    /* \r\n 行尾、空白行都算一行 */
    v = cn_highlight_validate("up\t2\t4\r\n\r\n  \t \r\n(\t1\t1\r\n");
    CHECK(v != NULL && strstr(v, "第 4 行") != NULL);
    sfree(v);

    CHECK(cn_highlight_validate("up\t2\t4\n \t\r\n\n") == NULL);
    CHECK(cn_highlight_validate(CN_HL_DEFAULT_RULES) == NULL);

    /* 常见的正则写法错误：每条都返回带行号的说明 */
    {
        static const char *broken[] = {
            "x{3,2}\t1\t1", "[\t1\t1", "[z-a]\t1\t1", "a)\t1\t1",
            "x\\C\t1\t1", "(?<=x+)y\t1\t1", "*x\t1\t1",
        };
        for (i = 0; i < (int)lenof(broken); i++) {
            v = cn_highlight_validate(broken[i]);
            CHECK(v != NULL);
            if (v) {
                CHECK(strstr(v, "第 1 行") != NULL);
                CHECK(has_non_ascii(v));
                sfree(v);
            }
        }
    }

    /* 没有错误的行不因后面的错误被误报：第 1 行合法，第 3 行出错 */
    v = cn_highlight_validate("up\t2\t4\n\nbad\n");
    CHECK(v != NULL && strstr(v, "第 3 行") != NULL);
    sfree(v);

    /* 255 条正好；256 条超限 */
    rules = make_rules(255);
    v = cn_highlight_validate(rules);
    CHECK(v == NULL);
    sfree(rules);
    rules = make_rules(256);
    v = cn_highlight_validate(rules);
    CHECK(v != NULL && strstr(v, "255") != NULL);
    sfree(v);
    sfree(rules);
}

/* 14、15：规则条数上限与越界取值 */
static void test_limits(void)
{
    static const char last[] = "k254";             /* 第 255 条规则 */
    static const char dropped[] = "k255";          /* 超出上限的第 256 条 */
    cn_highlight *hl;
    cn_hl_hit hit[16];
    char *rules = make_rules(256);

    CHECK(sizeof(last) == 5 && sizeof(dropped) == 5);
    hl = cn_highlight_create(rules);
    CHECK(cn_highlight_count(hl) == 255);
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)dropped,
                       (int)sizeof(dropped) - 1, hit);
    CHECK(hit[0] == 0 && hit[1] == 0 && hit[3] == 0 && hit[4] == 0xCC);
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)last,
                       (int)sizeof(last) - 1, hit);
    CHECK(hit[0] == 255 && hit[1] == 255 && hit[3] == 255 && hit[4] == 0xCC);
    /* 序号 1 与中间某一条也对得上号 */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)"k000",
                       (int)strlen("k000"), hit);
    CHECK(hit[0] == 1 && hit[3] == 1);
    cn_highlight_free(hl);
    sfree(rules);

    hl = cn_highlight_create("a\t1\t1\nb\t2\t2\nc\t3\t3");
    CHECK(cn_highlight_count(hl) == 3);
    CHECK(cn_highlight_colour(hl, 0) == -1);
    CHECK(cn_highlight_colour(hl, -1) == -1);
    CHECK(cn_highlight_colour(hl, 4) == -1);
    CHECK(cn_highlight_flags(hl, 0) == -1);
    CHECK(cn_highlight_flags(hl, -1) == -1);
    CHECK(cn_highlight_flags(hl, 4) == -1);
    CHECK(cn_highlight_colour(hl, 1) == 1 && cn_highlight_flags(hl, 1) == 1);
    CHECK(cn_highlight_colour(hl, 2) == 2 && cn_highlight_flags(hl, 2) == 2);
    CHECK(cn_highlight_colour(hl, 3) == 3 && cn_highlight_flags(hl, 3) == 3);
    cn_highlight_free(hl);
}

/* 建立匹配器时跳过的行：空行、空白行、坏行、编译不了的正则 */
static void test_create_skips(void)
{
    cn_highlight *hl = cn_highlight_create(
        "\n  \t \r\n"
        "up\t2\t4\r\n"
        "bad line\n"
        "x\t999\t1\n"
#ifdef CN_HIGHLIGHT_PCRE2
        "(\t1\t1\n"
        "x\\C\t1\t1\n"
#endif
        "down\t1\t4\t\n"       /* 标志位后面多一个制表符：尾随空白忽略 */
        "\t2\t4\n");           /* 空匹配内容：跳过 */
    CHECK(cn_highlight_count(hl) == 2);
    CHECK(cn_highlight_colour(hl, 1) == 2);
    CHECK(cn_highlight_flags(hl, 1) == 4);
    CHECK(cn_highlight_colour(hl, 2) == 1);
    CHECK(cn_highlight_flags(hl, 2) == 4);
    cn_highlight_free(hl);

    /* 只有空白字符的规则文本等于没有规则 */
    hl = cn_highlight_create(" \t\r\n\n\t");
    CHECK(cn_highlight_count(hl) == 0);
    cn_highlight_free(hl);

    /* 最后一个字段带尾随空格与回车（手工编辑配置时常见） */
    hl = cn_highlight_create("up\t2\t4 \r\n");
    CHECK(cn_highlight_count(hl) == 1);
    CHECK(cn_highlight_flags(hl, 1) == 4);
    cn_highlight_free(hl);

    /* 文件末尾没有换行符 */
    hl = cn_highlight_create("up\t2\t4\ndown\t1\t4");
    CHECK(cn_highlight_count(hl) == 2);
    cn_highlight_free(hl);
}

/* 整行不是合法 UTF-8：关键词规则照常，正则规则放弃这一行，都不崩 */
static void test_bad_utf8(void)
{
    static const char bad[] =
        "\xff\xfe" "up " "\xed\xa0\x83" "down" "\x80";  /* 代理码点的 UTF-8 */
    static const char lone[] = "\x80" "down" "\x80";    /* 孤立的续字节 */
    static const char mixed[] = "shutdown \xff down";
    cn_highlight *hl = cn_highlight_create(CN_HL_DEFAULT_RULES);
    cn_hl_hit hit[64];
    struct hitmap m;

    CHECK(strlen(bad) == 13 && strlen(lone) == 6 && strlen(mixed) == 15);
    /* mixed：shutdown 占 0 到 7，行尾的 down 占 11 到 14 */

    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)bad, (int)strlen(bad),
                       hit);
    map_init(&m, bad);
    map_span(&m, bad, "up", 0, 2);
    map_span(&m, bad, "down", 0, 1);
    map_check(&m, "invalid utf8: keywords still match", hit);
    CHECK(hit[13] == 0xCC);

    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)lone, (int)strlen(lone),
                       hit);
    map_init(&m, lone);
    map_span(&m, lone, "down", 0, 1);
    map_check(&m, "invalid utf8: lone continuation bytes", hit);
    CHECK(hit[6] == 0xCC);

#ifdef CN_HIGHLIGHT_PCRE2
    /*
     * 正则库会先检查从起点到行尾的整段 UTF-8：行里有一个坏字节，正则
     * 规则对整行都不命中，哪怕命中本身在坏字节之前（shutdown 没有被
     * 第 3 条标到）。关键词规则照常：行尾的 down 是第 1 条，而
     * shutdown 里的 down 因为整词判断不通过仍然不命中。
     */
    memset(hit, 0xCC, sizeof(hit));
    cn_highlight_match(hl, (const unsigned char *)mixed, (int)strlen(mixed),
                       hit);
    CHECK(hit[0] == 0 && hit[7] == 0);
    CHECK(hit[10] == 0 && hit[11] == 1 && hit[12] == 1 && hit[13] == 1 &&
          hit[14] == 1);
    CHECK(hit[15] == 0xCC);
#endif
    cn_highlight_free(hl);
}

/*
 * 规则文本的按行编辑（配置面板用）。行号从 1 数、空行也算。
 * 样例的物理行依次是：up、空行、两个空格加制表符、down（带回车）、
 * 空行、解析不了的一行、err（末尾没有换行符）。
 */
static void test_rules_edit(void)
{
    static const char src[] =
        "up\t2\t4\n" "\n" "  \t\n" "down\t1\t4\r\n" "\n" "bad line\n"
        "err\t9\t1";
    static const char full[] =
        "up\t2\t4\n" "\n" "  \t\n" "down\t1\t4\n" "\n" "bad line\n"
        "err\t9\t1\n";
    char *s, *t;
    int i;

    /* 物理行数 */
    CHECK(cn_hl_rules_lines(src) == 7);
    CHECK(cn_hl_rules_lines("") == 0);
    CHECK(cn_hl_rules_lines(NULL) == 0);

    /* 取行：回车与换行都去掉，越界返回 NULL */
    s = cn_hl_rules_get(src, 4);
    CHECK(s && strcmp(s, "down\t1\t4") == 0);
    sfree(s);
    s = cn_hl_rules_get(src, 7);
    CHECK(s && strcmp(s, "err\t9\t1") == 0);
    sfree(s);
    s = cn_hl_rules_get(src, 6);
    CHECK(s && strcmp(s, "bad line") == 0);
    sfree(s);
    s = cn_hl_rules_get(src, 2);
    CHECK(s && strcmp(s, "") == 0);
    sfree(s);
    s = cn_hl_rules_get(src, 3);
    CHECK(s && strcmp(s, "  \t") == 0);
    sfree(s);
    CHECK(cn_hl_rules_get(src, 0) == NULL);
    CHECK(cn_hl_rules_get(src, 8) == NULL);
    CHECK(cn_hl_rules_get(src, -1) == NULL);
    CHECK(cn_hl_rules_get("", 1) == NULL);
    CHECK(cn_hl_rules_get(NULL, 1) == NULL);

    /* 可解析的条数：空行、只有空白字符的行、坏行都不算 */
    CHECK(cn_hl_rules_count(src) == 3);
    CHECK(cn_hl_rules_count("") == 0);
    CHECK(cn_hl_rules_count(NULL) == 0);
    CHECK(cn_hl_rules_count(" \t\r\n\n") == 0);
    CHECK(cn_hl_rules_count(CN_HL_DEFAULT_RULES) == 11);

    /* 追加：回车去掉、末尾补上换行符 */
    s = cn_hl_rules_add(src, "x\t1\t0");
    CHECK(s && strcmp(s, "up\t2\t4\n" "\n" "  \t\n" "down\t1\t4\n" "\n"
                      "bad line\n" "err\t9\t1\n" "x\t1\t0\n") == 0);
    sfree(s);
    s = cn_hl_rules_add("", "x\t1\t0");
    CHECK(s && strcmp(s, "x\t1\t0\n") == 0);
    sfree(s);
    s = cn_hl_rules_add(NULL, "x\t1\t0");
    CHECK(s && strcmp(s, "x\t1\t0\n") == 0);
    sfree(s);

    /* 替换：坏行也能被替换掉 */
    s = cn_hl_rules_replace(src, 6, "fixed\t3\t0");
    CHECK(s && strcmp(s, "up\t2\t4\n" "\n" "  \t\n" "down\t1\t4\n" "\n"
                      "fixed\t3\t0\n" "err\t9\t1\n") == 0);
    sfree(s);
    s = cn_hl_rules_replace(src, 0, "x");
    CHECK(s && strcmp(s, src) == 0);             /* 越界：原样返回 */
    sfree(s);
    s = cn_hl_rules_replace(src, 8, "x");
    CHECK(s && strcmp(s, src) == 0);
    sfree(s);
    s = cn_hl_rules_replace(NULL, 1, "x");
    CHECK(s && strcmp(s, "") == 0);
    sfree(s);

    /* 删除：首行、尾行、中间行、删到一条不剩、越界 */
    s = cn_hl_rules_remove(src, 1);
    CHECK(s && strcmp(s, "\n" "  \t\n" "down\t1\t4\n" "\n" "bad line\n"
                      "err\t9\t1\n") == 0);
    sfree(s);
    s = cn_hl_rules_remove(src, 7);
    CHECK(s && strcmp(s, "up\t2\t4\n" "\n" "  \t\n" "down\t1\t4\n" "\n"
                      "bad line\n") == 0);
    sfree(s);
    s = cn_hl_rules_remove(src, 4);
    CHECK(s && strcmp(s, "up\t2\t4\n" "\n" "  \t\n" "\n" "bad line\n"
                      "err\t9\t1\n") == 0);
    sfree(s);
    s = cn_hl_rules_remove(src, 8);
    CHECK(s && strcmp(s, src) == 0);
    sfree(s);
    s = cn_hl_rules_remove("only\t1\t0\n", 1);
    CHECK(s && strcmp(s, "") == 0);
    sfree(s);
    s = cn_hl_rules_remove("", 1);
    CHECK(s && strcmp(s, "") == 0);
    sfree(s);
    s = cn_hl_rules_remove(NULL, 1);
    CHECK(s && strcmp(s, "") == 0);
    sfree(s);

    /* 相邻的非空行：跳过空行；到头返回 0 */
    CHECK(cn_hl_rules_neighbour(src, 0, true) == 1);
    CHECK(cn_hl_rules_neighbour(src, 1, true) == 4);
    CHECK(cn_hl_rules_neighbour(src, 4, true) == 6);
    CHECK(cn_hl_rules_neighbour(src, 6, true) == 7);
    CHECK(cn_hl_rules_neighbour(src, 7, true) == 0);
    CHECK(cn_hl_rules_neighbour(src, 9, true) == 0);
    CHECK(cn_hl_rules_neighbour(src, 7, false) == 6);
    CHECK(cn_hl_rules_neighbour(src, 6, false) == 4);
    CHECK(cn_hl_rules_neighbour(src, 4, false) == 1);
    CHECK(cn_hl_rules_neighbour(src, 1, false) == 0);
    CHECK(cn_hl_rules_neighbour(src, 0, false) == 0);
    CHECK(cn_hl_rules_neighbour("", 0, true) == 0);
    CHECK(cn_hl_rules_neighbour(NULL, 0, true) == 0);

    /*
     * 移动是两条规则的内容互换，中间的空行留在原地：规则之间的先后
     * 顺序因此对调，正是排序要的效果。
     */
    s = cn_hl_rules_move(src, 1, false);         /* up 往后与 down 换位 */
    CHECK(s && strcmp(s, "down\t1\t4\n" "\n" "  \t\n" "up\t2\t4\n" "\n"
                      "bad line\n" "err\t9\t1\n") == 0);
    sfree(s);
    s = cn_hl_rules_move(src, 6, true);          /* 坏行往前与 down 换位 */
    CHECK(s && strcmp(s, "up\t2\t4\n" "\n" "  \t\n" "bad line\n" "\n"
                      "down\t1\t4\n" "err\t9\t1\n") == 0);
    sfree(s);
    /* 到头、越界：原样返回 */
    s = cn_hl_rules_move(src, 1, true);
    CHECK(s && strcmp(s, src) == 0);
    sfree(s);
    s = cn_hl_rules_move(src, 7, false);
    CHECK(s && strcmp(s, src) == 0);
    sfree(s);
    s = cn_hl_rules_move(src, 0, true);
    CHECK(s && strcmp(s, src) == 0);
    sfree(s);
    s = cn_hl_rules_move(src, 9, false);
    CHECK(s && strcmp(s, src) == 0);
    sfree(s);
    s = cn_hl_rules_move(NULL, 1, true);
    CHECK(s && strcmp(s, "") == 0);
    sfree(s);
    /* 空行自己也能挪，不崩 */
    s = cn_hl_rules_move(src, 2, false);
    CHECK(s && strcmp(s, "up\t2\t4\n" "down\t1\t4\n" "  \t\n" "\n" "\n"
                      "bad line\n" "err\t9\t1\n") == 0);
    sfree(s);

    /* 一去一回回到原样：坏行往前挪到第 4 行，再往后挪回去 */
    s = cn_hl_rules_move(full, 6, true);
    CHECK(s && cn_hl_rules_neighbour(s, 1, true) == 4);
    t = cn_hl_rules_move(s, 4, false);
    CHECK(t && strcmp(t, full) == 0);
    sfree(t);
    sfree(s);

    /*
     * 默认规则没有空行：第 1 条（down）连着往后挪 10 次就到了末尾。
     * 每次都要移动它当时所在的行号——总去动第 1 行的话，换上来的
     * 另一条规则会被再换回去，两条规则来回震荡。
     */
    s = dupstr(CN_HL_DEFAULT_RULES);
    for (i = 1; i <= 10; i++) {
        t = cn_hl_rules_move(s, i, false);
        CHECK(t != NULL);
        sfree(s);
        s = t;
        t = cn_hl_rules_get(s, i + 1);           /* 它挪到了下一行 */
        CHECK(t && strcmp(t, "down\t9\t12") == 0);
        sfree(t);
    }
    t = cn_hl_rules_get(s, 11);
    CHECK(t && strcmp(t, "down\t9\t12") == 0);
    sfree(t);
    t = cn_hl_rules_get(s, 1);
    CHECK(t && strcmp(t, "up\t10\t12") == 0);
    sfree(t);
    CHECK(cn_hl_rules_count(s) == 11);
    CHECK(cn_highlight_validate(s) == NULL);     /* 移动不破坏任何一行 */
    sfree(s);

    /* 逐行取出再原样放回，文本不变 */
    s = dupstr(CN_HL_DEFAULT_RULES);
    for (i = 1; i <= 11; i++) {
        t = cn_hl_rules_get(CN_HL_DEFAULT_RULES, i);
        CHECK(t != NULL);
        {
            char *next = cn_hl_rules_replace(s, i, t);

            CHECK(next != NULL);
            sfree(s);
            s = next;
        }
        sfree(t);
    }
    CHECK(strcmp(s, CN_HL_DEFAULT_RULES) == 0);
    sfree(s);
}

/* 16：性能冒烟。宽松上限，只为防退化 */
static void test_perf(void)
{
    enum { ROWS = 60, COLS = 200, ROUNDS = 2000 };
    /* 行首保证有命中：接口名 20 + down 4 + 地址段 12 + up 2 = 38 字节 */
    static const char prefix[] = "GigabitEthernet0/0/1 down 192.0.2.1/30 up ";
    static const char alphabet[] =
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
        " ./:-_";
    cn_highlight *hl = cn_highlight_create(CN_HL_DEFAULT_RULES);
    unsigned char *text = snewn(ROWS * COLS, unsigned char);
    cn_hl_hit *hit = snewn(COLS, cn_hl_hit);
    double t0, dt;
    int r, c, nhits = 0;

    CHECK(sizeof(prefix) - 1 == 42);
    srand(20261205);
    for (r = 0; r < ROWS; r++) {
        unsigned char *p = text + r * COLS;

        memcpy(p, prefix, sizeof(prefix) - 1);
        for (c = sizeof(prefix) - 1; c < COLS; c++)
            p[c] = (unsigned char)alphabet[rand() % (sizeof(alphabet) - 1)];
    }
    memset(hit, 0, COLS);
    cn_highlight_match(hl, text, COLS, hit);
    for (c = 0; c < COLS; c++)
        if (hit[c])
            nhits++;
#ifdef CN_HIGHLIGHT_PCRE2
    CHECK(nhits >= 38);                 /* 随机部分可能再多命中一些 */
#else
    CHECK(nhits >= 6);
#endif

    t0 = now_sec();
    for (r = 0; r < ROUNDS; r++)
        for (c = 0; c < ROWS; c++)
            cn_highlight_match(hl, text + c * COLS, COLS, hit);
    dt = now_sec() - t0;

    printf("perf: %d rows x %d bytes x %d rounds: %.1f us per round of %d"
           " rows, %.3f us per row (hits in first row: %d)\n",
           ROWS, COLS, ROUNDS, dt * 1e6 / ROUNDS, ROWS,
           dt * 1e6 / ROUNDS / ROWS, nhits);
    CHECK(dt < 10.0);

    sfree(hit);
    sfree(text);
    cn_highlight_free(hl);
}

int main(void)
{
#ifdef CN_HIGHLIGHT_PCRE2
    printf("test_cn_highlight: built with PCRE2\n");
#else
    printf("test_cn_highlight: built without PCRE2 (keyword rules only)\n");
#endif
    test_keyword();
    test_regex();
    test_priority();
    test_default_rules();
    test_utf8();
    test_empty_and_bounds();
    test_parse_line();
    test_format_line();
    test_validate();
    test_limits();
    test_create_skips();
    test_bad_utf8();
    test_rules_edit();
    test_perf();

    if (nfails) {
        printf("test_cn_highlight: %d FAILURE(S)\n", nfails);
        return 1;
    }
    printf("test_cn_highlight: all tests passed\n");
    return 0;
}
