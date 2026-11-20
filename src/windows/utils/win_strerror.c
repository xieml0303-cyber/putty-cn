/*
 * Wrapper around the Windows FormatMessage system for retrieving the
 * text of a system error code, with a simple API similar to strerror.
 *
 * Works by keeping a tree234 containing mappings from system error
 * codes to strings. Entries allocated in this tree are simply never
 * freed.
 *
 * Also, the returned string has its trailing newline removed (so it
 * can go in places like the Event Log that never want a newline), and
 * is prefixed with the error number (so that if a user sends an error
 * report containing a translated error message we can't read, we can
 * still find out what the error actually was).
 */

#include "putty.h"

struct errstring {
    int error;
    char *text;
};

static int errstring_find(void *av, void *bv)
{
    int *a = (int *)av;
    struct errstring *b = (struct errstring *)bv;
    if (*a < b->error)
        return -1;
    if (*a > b->error)
        return +1;
    return 0;
}
static int errstring_compare(void *av, void *bv)
{
    struct errstring *a = (struct errstring *)av;
    return errstring_find(&a->error, bv);
}

static tree234 *errstrings = NULL;

const char *win_strerror(int error)
{
    struct errstring *es;

    if (!errstrings)
        errstrings = newtree234(errstring_compare);

    es = find234(errstrings, &error, errstring_find);

    if (!es) {
        /*
         * cn: 必须用宽字符版 FormatMessage，再显式转 UTF-8。
         * 原来的 FormatMessage（A 版）返回本机代码页（中文 Windows 是
         * GBK）的字节串，被当成 UTF-8 拼进弹窗后中文全部变成菱形问号，
         * 只有 "I/O" 这种纯 ASCII 片段幸存（串口断开弹窗实测）。
         * PuTTY 全工程的字符串都是 UTF-8，故此处以 CP_UTF8 转换。
         */
        wchar_t msgtext[65536]; /* maximum size for FormatMessage is 64K */
        char *msg_utf8;

        es = snew(struct errstring);
        es->error = error;
        if (!FormatMessageW((FORMAT_MESSAGE_FROM_SYSTEM |
                             FORMAT_MESSAGE_IGNORE_INSERTS), NULL, error,
                            MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                            msgtext, lenof(msgtext)-1, NULL)) {
            swprintf(msgtext, lenof(msgtext),
                     L"(unable to format: FormatMessage returned %u)",
                     (unsigned int)GetLastError());
        } else {
            size_t len = wcslen(msgtext);
            if (len > 0 && msgtext[len-1] == L'\n')
                msgtext[len-1] = L'\0';
            if (len > 1 && msgtext[len-2] == L'\r')
                msgtext[len-2] = L'\0';
        }
        msg_utf8 = dup_wc_to_mb(CP_UTF8, msgtext, "?");
        es->text = dupprintf("Error %d: %s", error, msg_utf8);
        sfree(msg_utf8);
        add234(errstrings, es);
    }

    return es->text;
}
