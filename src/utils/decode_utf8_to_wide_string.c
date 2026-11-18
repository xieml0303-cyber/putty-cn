/*
 * Decode a string of UTF-8 to a wchar_t string.
 */

#include "misc.h"

wchar_t *decode_utf8_to_wide_string(const char *s)
{
    wchar_t *ws = NULL;
    size_t wlen = 0, wsize = 0;

    /*
     * cn: 空指针直接返回 NULL，不进下面的 ptrlen_from_asciz（内含 strlen）。
     * 调用方 get_reg_sz 拿到 NULL 后会原样传给 RegQueryValueExW，
     * 那里 NULL 值名表示"读注册表默认值"，正是改造前 ANSI 接口的语义。
     * 此前缺这一判断，find_chm_from_installation 传 NULL leaf 时会崩在 strlen。
     */
    if (!s)
        return NULL;

    BinarySource src[1];
    BinarySource_BARE_INIT_PL(src, ptrlen_from_asciz(s));

    while (get_avail(src) > 0) {
        /*
         * decode_utf8_to_wchar might emit up to 2 wchar_t if wchar_t
         * is 16 bits (because of UTF-16 surrogates), but will emit at
         * most one if wchar_t is 32-bit
         */
        sgrowarrayn(ws, wsize, wlen, 1 + (sizeof(wchar_t) < 4));

        /* We ignore 'err': if it is set, then the character decode
         * function will have emitted U+FFFD REPLACEMENT CHARACTER,
         * which is what we'd have done in response anyway. */
        DecodeUTF8Failure err;
        wlen += decode_utf8_to_wchar(src, ws + wlen, &err);
    }

    /* Reallocate to the final size and append the trailing NUL */
    ws = sresize(ws, wlen + 1, wchar_t);
    ws[wlen] = L'\0';

    return ws;
}
