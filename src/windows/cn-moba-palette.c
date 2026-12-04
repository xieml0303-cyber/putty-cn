/*
 * cn: 读取 MobaXterm 的配色，换算成 PuTTY 调色板的 22 项颜色。
 * 接口语义与对应关系的说明见 cn-moba-palette.h。
 *
 * 解析部分只认 [Colors] 段里「键=R,G,B」形式的行，与其余内容无关，
 * 所以对方文件里有没有会话、密码等段都不影响，也不会被读出来。
 */
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "putty.h"

#include "cn-moba-palette.h"

/*
 * PuTTY 调色板的 22 项与对方键名的对应，顺序与 putty.h 的
 * CONF_COLOUR_LIST 一致。对方没有为「粗体前景」「粗体背景」「光标文字」
 * 单独定义颜色，这三项取最接近的替代，所以同一个对方键名会出现两次。
 */
static const struct {
    int index;                  /* CONF_COLOUR_* 的序号 */
    const char *moba;           /* 对方 [Colors] 段里的键名 */
} cn_moba_map[] = {
    { CONF_COLOUR_fg,           "ForegroundColour" },
    { CONF_COLOUR_fg_bold,      "BoldWhite" },
    { CONF_COLOUR_bg,           "BackgroundColour" },
    { CONF_COLOUR_bg_bold,      "BoldBlack" },
    { CONF_COLOUR_cursor_fg,    "BackgroundColour" },
    { CONF_COLOUR_cursor_bg,    "CursorColour" },
    { CONF_COLOUR_black,        "Black" },
    { CONF_COLOUR_black_bold,   "BoldBlack" },
    { CONF_COLOUR_red,          "Red" },
    { CONF_COLOUR_red_bold,     "BoldRed" },
    { CONF_COLOUR_green,        "Green" },
    { CONF_COLOUR_green_bold,   "BoldGreen" },
    { CONF_COLOUR_yellow,       "Yellow" },
    { CONF_COLOUR_yellow_bold,  "BoldYellow" },
    { CONF_COLOUR_blue,         "Blue" },
    { CONF_COLOUR_blue_bold,    "BoldBlue" },
    { CONF_COLOUR_magenta,      "Magenta" },
    { CONF_COLOUR_magenta_bold, "BoldMagenta" },
    { CONF_COLOUR_cyan,         "Cyan" },
    { CONF_COLOUR_cyan_bold,    "BoldCyan" },
    { CONF_COLOUR_white,        "White" },
    { CONF_COLOUR_white_bold,   "BoldWhite" },
};

/* 对方文件里最多能读到 4MB，超过视为不是预期的文件 */
#define CN_MOBA_MAX_FILE (4 * 1024 * 1024)

/* 不区分大小写：比较 a（n 字节，不以 NUL 结尾）与 b（NUL 结尾） */
static bool ci_equal(const char *a, size_t n, const char *b)
{
    size_t i;

    for (i = 0; i < n; i++) {
        int ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb)
            return false;
    }
    return b[i] == '\0';
}

/* 解析「R,G,B」，三个分量都在 0-255 之间才算成功；后面的内容忽略 */
static bool parse_rgb(const char *v, size_t n, unsigned char out[3])
{
    int i;

    for (i = 0; i < 3; i++) {
        int val = 0, digits = 0;

        while (n > 0 && *v == ' ') { v++; n--; }
        while (n > 0 && *v >= '0' && *v <= '9') {
            val = val * 10 + (*v - '0');
            v++;
            n--;
            digits++;
            if (val > 99999)
                return false;
        }
        while (n > 0 && *v == ' ') { v++; n--; }
        if (!digits || val > 255)
            return false;
        out[i] = (unsigned char)val;
        if (i < 2) {
            if (n == 0 || *v != ',')
                return false;
            v++;
            n--;
        }
    }
    return true;
}

static void parse_text(const char *p, size_t len, cn_moba_palette *pal,
                       int *found)
{
    bool in_colors = false, seen[lenof(cn_moba_map)];
    size_t i;

    for (i = 0; i < lenof(seen); i++)
        seen[i] = false;

    while (len > 0) {
        const char *line = p;
        size_t n = 0, m, s, k;

        while (n < len && p[n] != '\n')
            n++;

        m = n;
        while (m > 0 && (line[m-1] == '\r' || line[m-1] == ' ' ||
                         line[m-1] == '\t'))
            m--;
        s = 0;
        while (s < m && (line[s] == ' ' || line[s] == '\t'))
            s++;
        line += s;
        m -= s;

        if (m >= 2 && line[0] == '[' && line[m-1] == ']') {
            in_colors = ci_equal(line + 1, m - 2, "Colors");
        } else if (in_colors && m > 0) {
            size_t kend;
            unsigned char rgb[3];

            k = 0;
            while (k < m && line[k] != '=')
                k++;
            if (k >= m)
                goto next_line;

            /* 键名与等号之间、等号与取值之间的空白都不影响识别 */
            kend = k;
            while (kend > 0 && (line[kend-1] == ' ' || line[kend-1] == '\t'))
                kend--;
            if (kend == 0 || !parse_rgb(line + k + 1, m - k - 1, rgb))
                goto next_line;

            for (i = 0; i < lenof(cn_moba_map); i++) {
                size_t j;

                if (!ci_equal(line, kend, cn_moba_map[i].moba))
                    continue;
                pal->rgb[cn_moba_map[i].index][0] = rgb[0];
                pal->rgb[cn_moba_map[i].index][1] = rgb[1];
                pal->rgb[cn_moba_map[i].index][2] = rgb[2];

                /* 同一个对方键名若映射到多项，只在它第一次出现的那
                 * 一行计一次数 */
                for (j = 0; j < i; j++)
                    if (!strcmp(cn_moba_map[j].moba, cn_moba_map[i].moba))
                        break;
                if (j == i && !seen[i]) {
                    seen[i] = true;
                    (*found)++;
                }
            }
        }

      next_line:
        p += n;
        len -= n;
        if (len > 0) {
            p++;
            len--;
        }
    }
}

/*
 * 把 UTF-16 文本转成 UTF-8。wide 为 true 表示内容是 16 位码元（Windows
 * 上 wchar_t 正好 16 位），big_endian 为 true 时先逐码元交换字节。
 */
static char *utf16_to_utf8(const unsigned char *data, size_t len,
                           bool big_endian, size_t *outlen)
{
    size_t units = len / 2, n = 0, i;
    char *out = snewn(units * 4 + 1, char);

    for (i = 0; i < units; i++) {
        unsigned long c = big_endian
            ? (unsigned long)data[2*i] << 8 | data[2*i+1]
            : (unsigned long)data[2*i+1] << 8 | data[2*i];

        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < units) {
            unsigned long low = big_endian
                ? (unsigned long)data[2*i+2] << 8 | data[2*i+3]
                : (unsigned long)data[2*i+3] << 8 | data[2*i+2];

            if (low >= 0xDC00 && low <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                i++;
            }
        }
        if (c < 0x80) {
            out[n++] = (char)c;
        } else if (c < 0x800) {
            out[n++] = (char)(0xC0 | (c >> 6));
            out[n++] = (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out[n++] = (char)(0xE0 | (c >> 12));
            out[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[n++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[n++] = (char)(0xF0 | (c >> 18));
            out[n++] = (char)(0x80 | ((c >> 12) & 0x3F));
            out[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[n++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[n] = '\0';
    *outlen = n;
    return out;
}

bool cn_moba_palette_parse(const char *data, size_t len,
                           cn_moba_palette *pal)
{
    cn_moba_palette tmp;
    int found = 0;
    char *freeme = NULL;

    if (!data || !pal)
        return false;

    /*
     * 识别编码：先看 BOM（UTF-8、UTF-16LE、UTF-16BE）；没有 BOM 时，
     * 开头两个码元都形如「ASCII 字节后跟 0」就按 UTF-16 处理，否则按
     * 原字节（ANSI 或无 BOM 的 UTF-8）解析。本模块只读 ASCII 的段名、
     * 键名和数字，原字节解析对这两种编码都成立。
     */
    if (len >= 3 && (unsigned char)data[0] == 0xEF &&
        (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF) {
        data += 3;
        len -= 3;
    } else if (len >= 2 && (unsigned char)data[0] == 0xFF &&
               (unsigned char)data[1] == 0xFE) {
        freeme = utf16_to_utf8((const unsigned char *)data + 2, len - 2,
                               false, &len);
        data = freeme;
    } else if (len >= 2 && (unsigned char)data[0] == 0xFE &&
               (unsigned char)data[1] == 0xFF) {
        freeme = utf16_to_utf8((const unsigned char *)data + 2, len - 2,
                               true, &len);
        data = freeme;
    } else if (len >= 4 && data[1] == '\0' && data[3] == '\0') {
        freeme = utf16_to_utf8((const unsigned char *)data, len,
                               false, &len);
        data = freeme;
    } else if (len >= 4 && data[0] == '\0' && data[2] == '\0') {
        freeme = utf16_to_utf8((const unsigned char *)data, len,
                               true, &len);
        data = freeme;
    }

    tmp = *pal;
    parse_text(data, len, &tmp, &found);
    sfree(freeme);

    if (found == 0)
        return false;
    *pal = tmp;
    pal->found = found;
    return true;
}

bool cn_moba_palette_load(const char *utf8path, cn_moba_palette *pal)
{
    wchar_t *wpath = dup_mb_to_wc(CP_UTF8, utf8path);
    FILE *fp = wpath ? _wfopen(wpath, L"rb") : NULL;
    char *buf = NULL;
    long size;
    size_t got;
    bool ok;

    sfree(wpath);
    if (!fp)
        return false;

    if (fseek(fp, 0, SEEK_END) != 0)
        goto fail;
    size = ftell(fp);
    if (size <= 0 || size > CN_MOBA_MAX_FILE)
        goto fail;
    if (fseek(fp, 0, SEEK_SET) != 0)
        goto fail;
    buf = snewn(size, char);
    got = fread(buf, 1, size, fp);
    fclose(fp);
    fp = NULL;
    if (got != (size_t)size)
        goto fail;

    ok = cn_moba_palette_parse(buf, size, pal);
    sfree(buf);
    return ok;

  fail:
    if (fp)
        fclose(fp);
    sfree(buf);
    return false;
}

void cn_moba_palette_apply(const cn_moba_palette *pal, Conf *conf)
{
    int i, c;

    for (i = 0; i < CONF_NCOLOURS; i++)
        for (c = 0; c < 3; c++)
            conf_set_int_int(conf, CONF_colours, i * 3 + c,
                             pal->rgb[i][c]);
}

char *cn_moba_palette_locate(void)
{
    static const struct { const wchar_t *env; const wchar_t *tail; } cand[] = {
        { L"APPDATA",     L"\\MobaXterm\\MobaXterm.ini" },
        { L"USERPROFILE", L"\\Documents\\MobaXterm\\MobaXterm.ini" },
    };
    size_t i;

    for (i = 0; i < lenof(cand); i++) {
        wchar_t base[MAX_PATH], path[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(cand[i].env, base, lenof(base));
        char *utf8;

        if (n == 0 || n >= lenof(base))
            continue;
        if (swprintf(path, lenof(path), L"%ls%ls", base, cand[i].tail) < 0)
            continue;
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
            continue;
        utf8 = dup_wc_to_mb(CP_UTF8, path, "");
        if (utf8)
            return utf8;
    }
    return NULL;
}
