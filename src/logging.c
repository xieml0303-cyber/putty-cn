/*
 * Session logging.
 */

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

#include <time.h>
#include <assert.h>

#include "putty.h"

/* log session to file stuff ... */
struct LogContext {
    FILE *lgfp;
    enum { L_CLOSED, L_OPENING, L_OPEN, L_ERROR } state;
    bufchain queue;
    Filename *currlogfilename;
    LogPolicy *lp;
    Conf *conf;
    int logtype;                       /* cached out of conf */
    /*
     * cn: ASCII 会话日志的行缓冲（2026-11-17）。
     *
     * 华为 VRP 这类设备的 `---- More ----` 分页提示不是单独一行，而是在
     * **同一行**里写出来的：两个空格 + 「---- More ----」+ 一串空格（把
     * 后面的真内容挤到行尾）+ 本该显示的那行内容。终端上看着正常，因为
     * 提示确实占住了屏幕那一行；原样写进日志文件就变成
     *
     *     domain default
     *       ---- More ----                       domain default_admin
     *
     * 一行里塞了两截，读起来别扭。日志是逐字符实时写出的、没有整行视野，
     * 所以在这里缓存一整行，等换行时整体判断、清洗、落盘。
     *
     * 只对 ASCII 会话日志（LGTYP_ASCII）生效。SSH 包日志、原始数据日志
     * 一律直通，一个字节都不碰 —— 那些是给解析器吃的，不能改。
     */
    strbuf *ascii_line;
};

/*
 * cn: 判断一行是否为「分页提示 + 真内容」的合体行，是则返回真内容起点。
 *
 * 判据（照华为实际输出，2026-11-17 现场日志实测）：
 *   - 行首若干空格后紧跟 "---- More ----"；
 *   - 提示之后是**一段连续空白**（实测 41～42 个空格），把真内容推到行尾。
 *
 * 返回指针指向真内容的第一个字符；不是这种行返回 NULL。提示后直接就是
 * 行尾的纯提示行不算（那种本来就该原样保留）。
 */
static const char *cn_skip_more_prompt(const char *line, size_t len)
{
    size_t i = 0;

    while (i < len && line[i] == ' ')
        i++;
    if (len - i < 14 || memcmp(line + i, "---- More ----", 14) != 0)
        return NULL;
    i += 14;
    if (i >= len || line[i] != ' ')
        return NULL;
    while (i < len && line[i] == ' ')
        i++;
    if (i >= len)
        return NULL;                   /* 后面没内容，是纯提示行 */

    /*
     * cn: 这里把提示与其后的填充空格全部丢弃，只留真内容，得到顶格的一行。
     *
     * 曾经想过「填充空格数差 1 就说明原行有 1 列缩进」，据此把缩进还原。
     * 实测数据也确实吻合（42 个空格对应带 1 格缩进的行，41 个对应顶格
     * 行），但那个基准 41 依赖终端列宽与提示长度，换个窗口大小就失效，
     * 属于靠魔法数字猜排版 —— 一旦猜错就是给用户的配置备份文件凭空加
     * 空格，比顶格更糟。宁可统一顶格。
     *
     * 内容本身一个字节都不会丢：2026-11-17 用真实设备日志与设备侧导出
     * 逐字符比对过，去掉所有空白后两者长度与内容完全一致。
     */
    return line + i;
}

static Filename *xlatlognam(const Filename *s,
                            const char *hostname, int port,
                            const struct tm *tm);

/* cn: 行缓冲的两个内部函数，先声明给下面先出现的调用点用。 */
static void cn_flush_ascii_line(LogContext *ctx);
static void cn_ascii_line_put(LogContext *ctx, const char *data, size_t len);

/*
 * Internal wrapper function which must be called for _all_ output
 * to the log file. It takes care of opening the log file if it
 * isn't open, buffering data if it's in the process of being
 * opened asynchronously, etc.
 */
static void logwrite(LogContext *ctx, ptrlen data)
{
    /*
     * In state L_CLOSED, we call logfopen, which will set the state
     * to one of L_OPENING, L_OPEN or L_ERROR. Hence we process all of
     * those three _after_ processing L_CLOSED.
     */
    if (ctx->state == L_CLOSED)
        logfopen(ctx);

    if (ctx->state == L_OPENING) {
        bufchain_add(&ctx->queue, data.ptr, data.len);
    } else if (ctx->state == L_OPEN) {
        assert(ctx->lgfp);
        if (fwrite(data.ptr, 1, data.len, ctx->lgfp) < data.len) {
            logfclose(ctx);
            ctx->state = L_ERROR;
            lp_eventlog(ctx->lp, "已停止写入会话日志"
                        "，原因是写入时出错");
        }
    }                                  /* else L_ERROR, so ignore the write */
}

/*
 * Convenience wrapper on logwrite() which printf-formats the
 * string.
 */
static PRINTF_LIKE(2, 3) void logprintf(LogContext *ctx, const char *fmt, ...)
{
    va_list ap;
    char *data;

    va_start(ap, fmt);
    data = dupvprintf(fmt, ap);
    va_end(ap);

    logwrite(ctx, ptrlen_from_asciz(data));
    sfree(data);
}

/*
 * Flush any open log file.
 */
void logflush(LogContext *ctx)
{
    if (ctx->logtype > 0)
        if (ctx->state == L_OPEN)
            fflush(ctx->lgfp);
}

/*
 * cn: 查询当前日志是否处于「记录中」。
 *
 * 会话窗口的「会话日志」菜单需要按运行态置灰开始/停止两项，而 logtype
 * 是 LogContext 的内部字段（conf 里那个可能是用户配置的旧值，与运行态
 * 未必一致，不能拿来判断）。这里只暴露一个只读查询，不提供 setter ——
 * 改日志类型仍然走 log_reconfig。
 */
int log_get_logtype(LogContext *ctx)
{
    return ctx ? ctx->logtype : 0;
}

LogPolicy *log_get_policy(LogContext *ctx)
{
    return ctx->lp;
}

static void logfopen_callback(void *vctx, int mode)
{
    LogContext *ctx = (LogContext *)vctx;
    char buf[256], *event;
    struct tm tm;
    const char *fmode;
    bool shout = false;

    if (mode == 0) {
        ctx->state = L_ERROR;          /* disable logging */
    } else {
        fmode = (mode == 1 ? "ab" : "wb");
        ctx->lgfp = f_open(ctx->currlogfilename, fmode, false);
        if (ctx->lgfp) {
            ctx->state = L_OPEN;
        } else {
            ctx->state = L_ERROR;
            shout = true;
        }
    }

    if (ctx->state == L_OPEN && conf_get_bool(ctx->conf, CONF_logheader)) {
        /* Write header line into log file. */
        tm = ltime();
        strftime(buf, 24, "%Y.%m.%d %H:%M:%S", &tm);
        logprintf(ctx, "=~=~=~=~=~=~=~=~=~=~=~= PuTTY log %s"
                  " =~=~=~=~=~=~=~=~=~=~=~=\r\n", buf);
    }

    event = dupprintf("会话日志%s（%s 模式）写入文件：%s",
                      ctx->state == L_ERROR ?
                      (mode == 0 ? "已停止写入" : "写入出错") :
                      (mode == 1 ? "追加" : "正在写入新文件"),
                      (ctx->logtype == LGTYP_ASCII ? "ASCII" :
                       ctx->logtype == LGTYP_DEBUG ? "raw" :
                       ctx->logtype == LGTYP_PACKETS ? "SSH 数据包" :
                       ctx->logtype == LGTYP_SSHRAW ? "SSH 原始数据" :
                       "unknown"),
                      filename_to_str(ctx->currlogfilename));
    lp_eventlog(ctx->lp, event);
    if (shout) {
        /*
         * If we failed to open the log file due to filesystem error
         * (as opposed to user action such as clicking Cancel in the
         * askappend box), we should log it more prominently.
         */
        lp_logging_error(ctx->lp, event);
    }
    sfree(event);

    /*
     * Having either succeeded or failed in opening the log file,
     * we should write any queued data out.
     */
    assert(ctx->state != L_OPENING);   /* make _sure_ it won't be requeued */
    while (bufchain_size(&ctx->queue)) {
        ptrlen data = bufchain_prefix(&ctx->queue);
        logwrite(ctx, data);
        bufchain_consume(&ctx->queue, data.len);
    }
    logflush(ctx);
}

/*
 * Open the log file. Takes care of detecting an already-existing
 * file and asking the user whether they want to append, overwrite
 * or cancel logging.
 */
void logfopen(LogContext *ctx)
{
    struct tm tm;
    int mode;

    /* Prevent repeat calls */
    if (ctx->state != L_CLOSED)
        return;

    if (!ctx->logtype)
        return;

    tm = ltime();

    /* substitute special codes in file name */
    if (ctx->currlogfilename)
        filename_free(ctx->currlogfilename);
    ctx->currlogfilename =
        xlatlognam(conf_get_filename(ctx->conf, CONF_logfilename),
                   conf_dest(ctx->conf),    /* hostname or serial line */
                   conf_get_int(ctx->conf, CONF_port), &tm);

    if (open_for_write_would_lose_data(ctx->currlogfilename)) {
        int logxfovr = conf_get_int(ctx->conf, CONF_logxfovr);
        if (logxfovr != LGXF_ASK) {
            mode = ((logxfovr == LGXF_OVR) ? 2 : 1);
        } else
            mode = lp_askappend(ctx->lp, ctx->currlogfilename,
                                logfopen_callback, ctx);
    } else
        mode = 2;                      /* create == overwrite */

    if (mode < 0)
        ctx->state = L_OPENING;
    else
        logfopen_callback(ctx, mode);  /* open the file */
}

void logfclose(LogContext *ctx)
{
    /*
     * cn: 关文件前先把行缓冲里没换行的残余冲出去（2026-11-17）。
     * 设备最后一行常常没有换行符，不冲就会丢内容。必须在 fclose
     * 之前做 —— 否则 logwrite 会往已关闭的句柄写。
     */
    if (ctx->lgfp && ctx->ascii_line && ctx->ascii_line->len > 0)
        cn_flush_ascii_line(ctx);

    if (ctx->lgfp) {
        fclose(ctx->lgfp);
        ctx->lgfp = NULL;
    }
    ctx->state = L_CLOSED;
}

/*
 * Log session traffic.
 */
void logtraffic(LogContext *ctx, unsigned char c, int logmode)
{
    if (ctx->logtype > 0) {
        if (ctx->logtype == logmode) {
            /*
             * cn: ASCII 会话日志走行缓冲，其余（包日志 / 原始数据）直通。
             * 见 cn_flush_ascii_line 关于 `---- More ----` 的说明。
             */
            if (logmode == LGTYP_ASCII)
                cn_ascii_line_put(ctx, (const char *)&c, 1);
            else
                logwrite(ctx, make_ptrlen(&c, 1));
        }
    }
}

/*
 * cn: 把 ASCII 会话日志的一个字符送进行缓冲，遇到换行再清洗落盘
 * （2026-11-17）。
 *
 * 为什么要缓冲：华为 VRP 的 `---- More ----` 分页提示和真内容挤在同一行，
 * 只有拿到整行才能判断该不该剥掉提示。逐字符直写没有这个视野。
 *
 * 缓冲策略：
 *   - 攒到 '\n' 就认为一行结束，整行交给 cn_flush_ascii_line 处理；
 *   - 行太长（超过 8192 字节）时强制冲刷，防止无换行的巨量输出把内存拖爆。
 *
 * 注意 '\r' 也一起收进缓冲：Windows 下换行是 \r\n，只认 '\n' 就够，
 * 而单独的 '\r'（回行首重写）留在行内不影响清洗 —— 那类序列本来就会在
 * 终端层被拆成可见字符，落到日志里没有歧义。
 */
static void cn_ascii_line_put(LogContext *ctx, const char *data, size_t len)
{
    if (!ctx->ascii_line)
        ctx->ascii_line = strbuf_new();

    for (size_t i = 0; i < len; i++) {
        put_byte(ctx->ascii_line, (unsigned char)data[i]);
        if (data[i] == '\n')
            cn_flush_ascii_line(ctx);
        else if (ctx->ascii_line->len >= 8192)
            cn_flush_ascii_line(ctx);
    }
}

/*
 * cn: 行缓冲的落盘端（2026-11-17）。
 *
 * 若整行是「分页提示 + 真内容」的合体行，只写真内容（提示与那串填充空格
 * 全部剥掉，行首两个空格也一并去掉），这样日志读起来就是
 *
 *     domain default
 *     domain default_admin
 *
 * 而不是两截。其余行原样落盘，一个字节都不改。
 */
static void cn_flush_ascii_line(LogContext *ctx)
{
    strbuf *sb = ctx->ascii_line;
    if (!sb || sb->len == 0)
        return;

    const char *line = sb->s;
    size_t len = sb->len;

    /* 去掉行尾的 \r\n 或 \n 再判断，判断完照原样补回去 */
    size_t bodylen = len;
    while (bodylen > 0 && (line[bodylen - 1] == '\n' ||
                           line[bodylen - 1] == '\r'))
        bodylen--;

    const char *real = cn_skip_more_prompt(line, bodylen);
    if (real) {
        /* 真内容起点：从提示后面那串空格之后开始 */
        size_t skip = (size_t)(real - line);
        logwrite(ctx, make_ptrlen(real, bodylen - skip));
        logwrite(ctx, PTRLEN_LITERAL("\r\n"));
    } else {
        logwrite(ctx, make_ptrlen(line, len));
    }

    strbuf_clear(sb);
}

/*
 * Log one graphic character, given as a Unicode code point.
 *
 * The original logtraffic() above takes a single byte, which is fine for
 * pure-ASCII traffic but silently drops anything else: by the time a
 * character reaches term_display_graphic_char() it has already been
 * decoded, so a CJK character arrives as a code point like 0x4E2D rather
 * than as the individual UTF-8 bytes that came off the wire. Writing that
 * code point as one byte would truncate it; the pre-existing charset test
 * in terminal.c avoided the corruption by refusing to log non-ASCII at
 * all, which is why Chinese text used to vanish from the log file.
 *
 * Re-encode the code point as UTF-8 and log those bytes, so the file stays
 * in the same encoding the remote side actually sent.
 */
void logtraffic_cp(LogContext *ctx, unsigned long c, int logmode)
{
    unsigned char buf[4];
    size_t len;

    if (ctx->logtype <= 0 || ctx->logtype != logmode)
        return;

    if (c < 0x80) {
        buf[0] = (unsigned char)c;
        len = 1;
    } else if (c < 0x800) {
        buf[0] = (unsigned char)(0xC0 | (c >> 6));
        buf[1] = (unsigned char)(0x80 | (c & 0x3F));
        len = 2;
    } else if (c < 0x10000) {
        buf[0] = (unsigned char)(0xE0 | (c >> 12));
        buf[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        buf[2] = (unsigned char)(0x80 | (c & 0x3F));
        len = 3;
    } else {
        buf[0] = (unsigned char)(0xF0 | (c >> 18));
        buf[1] = (unsigned char)(0x80 | ((c >> 12) & 0x3F));
        buf[2] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        buf[3] = (unsigned char)(0x80 | (c & 0x3F));
        len = 4;
    }

    /*
     * cn: ASCII 会话日志走行缓冲，好整行判断要不要剥掉 `---- More ----`
     * 分页提示（见 cn_flush_ascii_line）；其余日志类型直通。
     */
    if (logmode == LGTYP_ASCII)
        cn_ascii_line_put(ctx, (const char *)buf, len);
    else
        logwrite(ctx, make_ptrlen(buf, len));
}

static void logevent_internal(LogContext *ctx, const char *event)
{
    if (ctx->logtype == LGTYP_PACKETS || ctx->logtype == LGTYP_SSHRAW) {
        logprintf(ctx, "Event Log: %s\r\n", event);
        logflush(ctx);
    }
    lp_eventlog(ctx->lp, event);
}

void logevent(LogContext *ctx, const char *event)
{
    if (!ctx)
        return;

    /*
     * Replace newlines in Event Log messages with spaces. (Sometimes
     * the same message string is reused for the Event Log and a GUI
     * dialog box; newlines are sometimes appropriate in the latter,
     * but never in the former.)
     */
    if (strchr(event, '\n') || strchr(event, '\r')) {
        char *dup = dupstr(event);
        char *p = dup, *q = dup;
        while (*p) {
            if (*p == '\r' || *p == '\n') {
                do {
                    p++;
                } while (*p == '\r' || *p == '\n');
                *q++ = ' ';
            } else {
                *q++ = *p++;
            }
        }
        *q = '\0';
        logevent_internal(ctx, dup);
        sfree(dup);
    } else {
        logevent_internal(ctx, event);
    }
}

/*
 * Log an SSH packet.
 * If n_blanks != 0, blank or omit some parts.
 * Set of blanking areas must be in increasing order.
 */
void log_packet(LogContext *ctx, int direction, int type,
                const char *texttype, const void *data, size_t len,
                int n_blanks, const struct logblank_t *blanks,
                const unsigned long *seq,
                unsigned downstream_id, const char *additional_log_text)
{
    char dumpdata[128], smalldata[5];
    size_t p = 0, b = 0, omitted = 0;
    int output_pos = 0; /* NZ if pending output in dumpdata */

    if (!(ctx->logtype == LGTYP_SSHRAW ||
          (ctx->logtype == LGTYP_PACKETS && texttype)))
        return;

    /* Packet header. */
    if (texttype) {
        logprintf(ctx, "%s packet ",
                  direction == PKT_INCOMING ? "Incoming" : "Outgoing");

        if (seq)
            logprintf(ctx, "#0x%lx, ", *seq);

        logprintf(ctx, "type %d / 0x%02x (%s)", type, type, texttype);

        if (downstream_id) {
            logprintf(ctx, " on behalf of downstream #%u", downstream_id);
            if (additional_log_text)
                logprintf(ctx, " (%s)", additional_log_text);
        }

        logprintf(ctx, "\r\n");
    } else {
        /*
         * Raw data is logged with a timestamp, so that it's possible
         * to determine whether a mysterious delay occurred at the
         * client or server end. (Timestamping the raw data avoids
         * cluttering the normal case of only logging decrypted SSH
         * messages, and also adds conceptual rigour in the case where
         * an SSH message arrives in several pieces.)
         */
        char buf[256];
        struct tm tm;
        tm = ltime();
        strftime(buf, 24, "%Y-%m-%d %H:%M:%S", &tm);
        logprintf(ctx, "%s raw data at %s\r\n",
                  direction == PKT_INCOMING ? "Incoming" : "Outgoing",
                  buf);
    }

    /*
     * Output a hex/ASCII dump of the packet body, blanking/omitting
     * parts as specified.
     */
    while (p < len) {
        int blktype;

        /* Move to a current entry in the blanking array. */
        while ((b < n_blanks) &&
               (p >= blanks[b].offset + blanks[b].len))
            b++;
        /* Work out what type of blanking to apply to
         * this byte. */
        blktype = PKTLOG_EMIT; /* default */
        if ((b < n_blanks) &&
            (p >= blanks[b].offset) &&
            (p < blanks[b].offset + blanks[b].len))
            blktype = blanks[b].type;

        /* If we're about to stop omitting, it's time to say how
         * much we omitted. */
        if ((blktype != PKTLOG_OMIT) && omitted) {
            logprintf(ctx, "  (%"SIZEu" byte%s omitted)\r\n",
                      omitted, (omitted==1?"":"s"));
            omitted = 0;
        }

        /* (Re-)initialise dumpdata as necessary
         * (start of row, or if we've just stopped omitting) */
        if (!output_pos && !omitted)
            sprintf(dumpdata, "  %08"SIZEx"%*s\r\n",
                    p-(p%16), 1+3*16+2+16, "");

        /* Deal with the current byte. */
        if (blktype == PKTLOG_OMIT) {
            omitted++;
        } else {
            int c;
            if (blktype == PKTLOG_BLANK) {
                c = 'X';
                sprintf(smalldata, "XX");
            } else {  /* PKTLOG_EMIT */
                c = ((const unsigned char *)data)[p];
                sprintf(smalldata, "%02x", c);
            }
            dumpdata[10+2+3*(p%16)] = smalldata[0];
            dumpdata[10+2+3*(p%16)+1] = smalldata[1];
            dumpdata[10+1+3*16+2+(p%16)] = (c >= 0x20 && c < 0x7F ? c : '.');
            output_pos = (p%16) + 1;
        }

        p++;

        /* Flush row if necessary */
        if (((p % 16) == 0) || (p == len) || omitted) {
            if (output_pos) {
                strcpy(dumpdata + 10+1+3*16+2+output_pos, "\r\n");
                logwrite(ctx, ptrlen_from_asciz(dumpdata));
                output_pos = 0;
            }
        }

    }

    /* Tidy up */
    if (omitted)
        logprintf(ctx, "  (%"SIZEu" byte%s omitted)\r\n",
                  omitted, (omitted==1?"":"s"));
    logflush(ctx);
}

LogContext *log_init(LogPolicy *lp, Conf *conf)
{
    LogContext *ctx = snew(LogContext);
    ctx->lgfp = NULL;
    ctx->state = L_CLOSED;
    ctx->lp = lp;
    ctx->conf = conf_copy(conf);
    ctx->logtype = conf_get_int(ctx->conf, CONF_logtype);
    ctx->currlogfilename = NULL;
    /*
     * cn: 行缓冲延迟到第一次写 ASCII 日志时才创建（见 cn_ascii_line_put）。
     * snew 不做零初始化，这里必须显式置 NULL —— 漏掉的话 log_free 会拿
     * 野指针去 strbuf_free，直接崩。
     */
    ctx->ascii_line = NULL;
    bufchain_init(&ctx->queue);
    return ctx;
}

void log_free(LogContext *ctx)
{
    logfclose(ctx);
    /* cn: 行缓冲是本次改造新增的持有物，必须显式释放。 */
    if (ctx->ascii_line)
        strbuf_free(ctx->ascii_line);
    bufchain_clear(&ctx->queue);
    if (ctx->currlogfilename)
        filename_free(ctx->currlogfilename);
    conf_free(ctx->conf);
    sfree(ctx);
}

void log_reconfig(LogContext *ctx, Conf *conf)
{
    bool reset_logging;

    if (!filename_equal(conf_get_filename(ctx->conf, CONF_logfilename),
                        conf_get_filename(conf, CONF_logfilename)) ||
        conf_get_int(ctx->conf, CONF_logtype) !=
        conf_get_int(conf, CONF_logtype))
        reset_logging = true;
    else
        reset_logging = false;

    if (reset_logging)
        logfclose(ctx);

    conf_free(ctx->conf);
    ctx->conf = conf_copy(conf);

    ctx->logtype = conf_get_int(ctx->conf, CONF_logtype);

    if (reset_logging)
        logfopen(ctx);
}

/*
 * translate format codes into time/date strings
 * and insert them into log file name
 *
 * "&Y":YYYY   "&m":MM   "&d":DD   "&T":hhmmss   "&h":<hostname>   "&&":&
 */
static Filename *xlatlognam(const Filename *src,
                            const char *hostname, int port,
                            const struct tm *tm)
{
    char buf[32];
    const char *bufp;
    int size;
    strbuf *buffer;
    const char *s;
    Filename *ret;

    buffer = strbuf_new();
    s = filename_to_str(src);

    while (*s) {
        bool sanitise = false;
        /* Let (bufp, len) be the string to append. */
        bufp = buf;                    /* don't usually override this */
        if (*s == '&') {
            char c;
            s++;
            size = 0;
            if (*s) switch (c = *s++, tolower((unsigned char)c)) {
              case 'y':
                size = strftime(buf, sizeof(buf), "%Y", tm);
                break;
              case 'm':
                size = strftime(buf, sizeof(buf), "%m", tm);
                break;
              case 'd':
                size = strftime(buf, sizeof(buf), "%d", tm);
                break;
              case 't':
                size = strftime(buf, sizeof(buf), "%H%M%S", tm);
                break;
              case 'h':
                bufp = hostname;
                size = strlen(bufp);
                break;
              case 'p':
                size = sprintf(buf, "%d", port);
                break;
              default:
                buf[0] = '&';
                size = 1;
                if (c != '&')
                    buf[size++] = c;
            }
            /* Never allow path separators - or any other illegal
             * filename character - to come out of any of these
             * auto-format directives. E.g. 'hostname' can contain
             * colons, if it's an IPv6 address, and colons aren't
             * legal in filenames on Windows. */
            sanitise = true;
        } else {
            buf[0] = *s++;
            size = 1;
        }
        while (size-- > 0) {
            char c = *bufp++;
            if (sanitise)
                c = filename_char_sanitise(c);
            put_byte(buffer, c);
        }
    }

    ret = filename_from_str(buffer->s);
    strbuf_free(buffer);
    return ret;
}
