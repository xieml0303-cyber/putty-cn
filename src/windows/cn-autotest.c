/*
 * cn: 配置框脚本化 smoke 测试（方案 A）。
 *
 * 只是把配置框里那套 dialog 控件用 Win32 消息驱动一遍，不引入任何
 * 外部依赖，也不改 UI 架构。脚本在配置框 WM_INITDIALOG 完成后由
 * 一个短定时器触发，逐行执行；执行完直接结束对话框，进程退出。
 *
 * 脚本语法（每行一条，空行与 # 开头为注释）：
 *
 *   set host|port|user|pass <值>      往对应输入框写值（走真实 handler）
 *   click ssh|telnet|serial           点连接类型单选
 *   expect proto ssh|telnet|serial    断言当前连接类型
 *   expect field host|port|user|pass [值]   断言输入框显示值
 *   select history <行号>             选会话历史中的一行（无历史则 SKIP）
 *   expect listsel 0|1                断言历史列表有无选中
 *   save width pass base              记录密码框当前宽度
 *   expect width pass gt|lt|eq base   断言密码框宽度相对基准
 *   log <文本>                        往报告里记一行备注
 *
 * 控件定位全部按类名 / 样式 / 文本，不按控件 ID（ID 是运行时分配的）。
 */

#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <string.h>

#include "putty.h"
#include "cn-autotest.h"

#define CN_AT_TIMER_ID  0xCA01
#define CN_AT_DELAY_MS  200

struct cn_ui {
    HWND dlg;
    HWND proto_ssh, proto_telnet, proto_serial;
    HWND host, port, user, pass, list;
};

struct cn_test {
    struct cn_ui ui;
    FILE *fp;
    int pass, fail, skip;
    int base_pass_width;
    bool have_base;
    bool list_indeterminate;    /* 历史为空：选中相关断言转 SKIP */
};

static bool cn_at_active;
static HWND cn_at_dialog;
static char *cn_at_script;
static char *cn_at_report_path;

/* ----------------------------------------------------------------------
 * 文件读取与报告输出。
 */

static FILE *cn_at_fopen_utf8(const char *path, const wchar_t *mode)
{
    wchar_t *wpath = dup_mb_to_wc(CP_UTF8, path);
    FILE *fp = _wfopen(wpath, mode);
    sfree(wpath);
    return fp;
}

static char *cn_at_read_file(const char *path)
{
    FILE *fp = cn_at_fopen_utf8(path, L"rb");
    if (!fp)
        return NULL;

    fseek(fp, 0, SEEK_END);
    long len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (len < 0) {
        fclose(fp);
        return NULL;
    }

    char *buf = snewn(len + 1, char);
    size_t got = fread(buf, 1, len, fp);
    buf[got] = '\0';
    fclose(fp);

    /* 跳过 UTF-8 BOM。 */
    if (got >= 3 && (unsigned char)buf[0] == 0xEF &&
        (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF)
        memmove(buf, buf + 3, got - 3 + 1);

    return buf;
}

/* ----------------------------------------------------------------------
 * 控件定位。
 */

static wchar_t *cn_at_get_text(HWND h)
{
    int len = GetWindowTextLengthW(h);
    wchar_t *buf = snewn(len + 1, wchar_t);
    GetWindowTextW(h, buf, len + 1);
    return buf;
}

static bool cn_at_has_style(HWND h, LONG bits)
{
    return (GetWindowLongW(h, GWL_STYLE) & bits) == bits;
}

/*
 * 单选按钮的显示文本可能带助记符（"&SSH" 或 "SSH(&S)"）。这里去掉
 * '&' 再按前缀匹配 —— 协议名之间没有互为前缀的情况，前缀匹配是安全的。
 */
static bool cn_at_btn_text_is(const wchar_t *text, const char *utf8)
{
    wchar_t clean[64];
    int n = 0;
    for (const wchar_t *p = text; *p && n < lenof(clean) - 1; p++)
        if (*p != '&')
            clean[n++] = *p;
    clean[n] = 0;

    wchar_t *expect = dup_mb_to_wc(CP_UTF8, utf8);
    bool eq = !wcsncmp(clean, expect, wcslen(expect));
    sfree(expect);
    return eq;
}

static BOOL CALLBACK cn_at_enum(HWND h, LPARAM lp)
{
    struct cn_ui *ui = (struct cn_ui *)lp;
    wchar_t cls[64];

    if (!cn_at_has_style(h, WS_VISIBLE))
        return TRUE;
    if (!GetClassNameW(h, cls, lenof(cls)))
        return TRUE;

    if (!wcscmp(cls, L"Button")) {
        wchar_t *text = cn_at_get_text(h);
        if (cn_at_btn_text_is(text, "SSH"))
            ui->proto_ssh = h;
        else if (cn_at_btn_text_is(text, "Telnet"))
            ui->proto_telnet = h;
        else if (cn_at_btn_text_is(text, "串口"))
            ui->proto_serial = h;
        sfree(text);
    } else if (!wcscmp(cls, L"ComboBox")) {
        /*
         * 会话页有两个 combo：主机名（左）与端口/波特率（右）。按屏幕
         * 横坐标区分，左的是主机名。
         */
        if (!ui->host) {
            ui->host = h;
        } else if (!ui->port) {
            RECT r, rh;
            GetWindowRect(h, &r);
            GetWindowRect(ui->host, &rh);
            if (r.left < rh.left) {
                ui->port = ui->host;
                ui->host = h;
            } else {
                ui->port = h;
            }
        }
    } else if (!wcscmp(cls, L"Edit") && GetParent(h) == ui->dlg) {
        if (cn_at_has_style(h, ES_PASSWORD))
            ui->pass = h;
        else if (!ui->user)
            ui->user = h;
    } else if (!wcscmp(cls, L"ListBox") && cn_at_has_style(h, LBS_NOTIFY)) {
        ui->list = h;
    }
    return TRUE;
}

static void cn_at_enum_controls(HWND dlg, struct cn_ui *ui)
{
    memset(ui, 0, sizeof(*ui));
    ui->dlg = dlg;
    EnumChildWindows(dlg, cn_at_enum, (LPARAM)ui);
}

/* ----------------------------------------------------------------------
 * 输入框写值与读值。
 */

static bool cn_at_is_combo(HWND h)
{
    wchar_t cls[32];
    return GetClassNameW(h, cls, lenof(cls)) && !wcscmp(cls, L"ComboBox");
}

static void cn_at_set_text(HWND h, const char *utf8)
{
    if (!h)
        return;

    wchar_t *w = dup_mb_to_wc(CP_UTF8, utf8 ? utf8 : "");
    HWND target = h;

    if (cn_at_is_combo(h)) {
        COMBOBOXINFO cbi;
        memset(&cbi, 0, sizeof(cbi));
        cbi.cbSize = sizeof(cbi);
        if (GetComboBoxInfo(h, &cbi) && cbi.hwndItem)
            target = cbi.hwndItem;
    }

    SendMessageW(target, WM_SETTEXT, 0, (LPARAM)w);
    sfree(w);

    /*
     * SetWindowText 的通知行为随控件状态而异，显式补一条变更通知，
     * 保证配置处理器立刻同步 Conf —— 脚本下一步断言读到的才是新值。
     */
    if (cn_at_is_combo(h))
        SendMessageW(cn_at_dialog, WM_COMMAND,
                     MAKEWPARAM(GetDlgCtrlID(h), CBN_EDITCHANGE), (LPARAM)h);
    else
        SendMessageW(cn_at_dialog, WM_COMMAND,
                     MAKEWPARAM(GetDlgCtrlID(h), EN_CHANGE), (LPARAM)h);
}

/* ----------------------------------------------------------------------
 * 断言与报告。
 */

static void cn_at_result(struct cn_test *t, bool ok, bool skipped,
                         int lineno, const char *what, const char *detail)
{
    const char *tag = skipped ? "SKIP" : (ok ? "PASS" : "FAIL");
    if (skipped)
        t->skip++;
    else if (ok)
        t->pass++;
    else
        t->fail++;

    fprintf(t->fp, "[%s] 第 %d 行: %s", tag, lineno, what);
    if (detail && *detail)
        fprintf(t->fp, "  —— %s", detail);
    fprintf(t->fp, "\n");
}

static bool cn_at_eq_ws(const wchar_t *actual, const char *expected_utf8)
{
    wchar_t *expected = dup_mb_to_wc(CP_UTF8, expected_utf8 ? expected_utf8 : "");
    bool eq = !wcscmp(actual, expected);
    sfree(expected);
    return eq;
}

/* ----------------------------------------------------------------------
 * 命令分发。
 */

/*
 * cn: 分词与取剩余文本。行尾的 '\r' 一律按空白处理 —— 脚本常以
 * CRLF 保存（Windows 编辑器、core.autocrlf 的 checkout 都会这样），
 * 只按 '\n' 切行会让最后一个 token 带上 '\r'，断言与控件名全部失配。
 */
static char *cn_at_tok(char **pp)
{
    char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == '\r')
        p++;
    if (!*p) {
        *pp = p;
        return NULL;
    }
    char *start = p;
    while (*p && *p != ' ' && *p != '\t' && *p != '\r')
        p++;
    if (*p)
        *p++ = '\0';
    *pp = p;
    return start;
}

static char *cn_at_rest(char **pp)
{
    char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == '\r')
        p++;
    char *end = p + strlen(p);
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
        end--;
    *end = '\0';
    *pp = end;
    return p;
}

static HWND cn_at_proto_hwnd(struct cn_ui *ui, const char *name)
{
    if (!strcmp(name, "ssh"))
        return ui->proto_ssh;
    if (!strcmp(name, "telnet"))
        return ui->proto_telnet;
    if (!strcmp(name, "serial"))
        return ui->proto_serial;
    return NULL;
}

static const char *cn_at_proto_name(struct cn_ui *ui)
{
    if (ui->proto_ssh && SendMessageW(ui->proto_ssh, BM_GETCHECK, 0, 0) == BST_CHECKED)
        return "ssh";
    if (ui->proto_telnet && SendMessageW(ui->proto_telnet, BM_GETCHECK, 0, 0) == BST_CHECKED)
        return "telnet";
    if (ui->proto_serial && SendMessageW(ui->proto_serial, BM_GETCHECK, 0, 0) == BST_CHECKED)
        return "serial";
    return "?";
}

static HWND cn_at_field_hwnd(struct cn_ui *ui, const char *name)
{
    if (!strcmp(name, "host"))
        return ui->host;
    if (!strcmp(name, "port"))
        return ui->port;
    if (!strcmp(name, "user"))
        return ui->user;
    if (!strcmp(name, "pass"))
        return ui->pass;
    return NULL;
}

static void cn_at_run_command(struct cn_test *t, int lineno, char *line)
{
    char *p = line;
    char *cmd = cn_at_tok(&p);
    char detail[512];

    if (!cmd)
        return;

    if (!strcmp(cmd, "log")) {
        char *text = cn_at_rest(&p);
        fprintf(t->fp, "       %s\n", text);
        return;
    }

    if (!strcmp(cmd, "set")) {
        char *field = cn_at_tok(&p);
        char *value = cn_at_rest(&p);
        HWND h = field ? cn_at_field_hwnd(&t->ui, field) : NULL;
        if (!h) {
            snprintf(detail, sizeof(detail), "未知输入框 \"%s\"", field ? field : "");
            cn_at_result(t, false, false, lineno, line, detail);
            return;
        }
        cn_at_set_text(h, value);
        snprintf(detail, sizeof(detail), "%s <- \"%s\"", field, value);
        cn_at_result(t, true, false, lineno, line, detail);
        return;
    }

    if (!strcmp(cmd, "click")) {
        char *name = cn_at_tok(&p);
        HWND h = name ? cn_at_proto_hwnd(&t->ui, name) : NULL;
        if (!h) {
            snprintf(detail, sizeof(detail), "找不到连接类型 \"%s\"",
                     name ? name : "");
            cn_at_result(t, false, false, lineno, line, detail);
            return;
        }
        SendMessageW(h, BM_CLICK, 0, 0);
        snprintf(detail, sizeof(detail), "当前 %s", cn_at_proto_name(&t->ui));
        cn_at_result(t, true, false, lineno, line, detail);
        return;
    }

    if (!strcmp(cmd, "expect")) {
        char *kind = cn_at_tok(&p);
        if (!kind) {
            cn_at_result(t, false, false, lineno, line, "缺少 expect 子项");
            return;
        }

        if (!strcmp(kind, "proto")) {
            char *name = cn_at_tok(&p);
            const char *actual = cn_at_proto_name(&t->ui);
            bool ok = name && !strcmp(actual, name);
            snprintf(detail, sizeof(detail), "期望 %s，实际 %s",
                     name ? name : "?", actual);
            cn_at_result(t, ok, false, lineno, line, detail);
            return;
        }

        if (!strcmp(kind, "field")) {
            char *field = cn_at_tok(&p);
            char *expected = cn_at_rest(&p);
            HWND h = field ? cn_at_field_hwnd(&t->ui, field) : NULL;
            if (!h) {
                snprintf(detail, sizeof(detail), "未知输入框 \"%s\"",
                         field ? field : "");
                cn_at_result(t, false, false, lineno, line, detail);
                return;
            }
            wchar_t *actual = cn_at_get_text(h);
            bool ok = cn_at_eq_ws(actual, expected);
            char *actual_u = dup_wc_to_mb(CP_UTF8, actual, "");
            snprintf(detail, sizeof(detail), "期望 \"%s\"，实际 \"%s\"",
                     expected, actual_u);
            sfree(actual_u);
            sfree(actual);
            cn_at_result(t, ok, false, lineno, line, detail);
            return;
        }

        if (!strcmp(kind, "listsel")) {
            char *want = cn_at_tok(&p);
            if (!t->ui.list) {
                cn_at_result(t, false, false, lineno, line, "找不到会话列表");
                return;
            }
            if (t->list_indeterminate) {
                cn_at_result(t, false, true, lineno, line, "历史为空，跳过");
                return;
            }
            int cur = (int)SendMessageW(t->ui.list, LB_GETCURSEL, 0, 0);
            bool ok = (cur >= 0) == (want && !strcmp(want, "1"));
            snprintf(detail, sizeof(detail), "期望选中=%s，实际 %d",
                     want ? want : "?", cur);
            cn_at_result(t, ok, false, lineno, line, detail);
            return;
        }

        if (!strcmp(kind, "width")) {
            char *field = cn_at_tok(&p);
            char *op = cn_at_tok(&p);
            char *ref = cn_at_tok(&p);
            if (!t->ui.pass || !field || strcmp(field, "pass") || !op ||
                !ref || strcmp(ref, "base") || !t->have_base) {
                cn_at_result(t, false, false, lineno, line,
                             "width 断言参数不完整（需 save width pass base）");
                return;
            }
            RECT r;
            GetWindowRect(t->ui.pass, &r);
            int width = r.right - r.left;
            bool ok;
            if (!strcmp(op, "gt"))
                ok = width > t->base_pass_width;
            else if (!strcmp(op, "lt"))
                ok = width < t->base_pass_width;
            else if (!strcmp(op, "eq"))
                ok = width == t->base_pass_width;
            else
                ok = false;
            snprintf(detail, sizeof(detail), "%s 宽度 %d，基准 %d",
                     op, width, t->base_pass_width);
            cn_at_result(t, ok, false, lineno, line, detail);
            return;
        }

        snprintf(detail, sizeof(detail), "未知 expect 子项 \"%s\"", kind);
        cn_at_result(t, false, false, lineno, line, detail);
        return;
    }

    if (!strcmp(cmd, "save")) {
        char *kind = cn_at_tok(&p);
        char *field = cn_at_tok(&p);
        char *name = cn_at_tok(&p);
        if (kind && field && name && !strcmp(kind, "width") &&
            !strcmp(field, "pass") && !strcmp(name, "base") && t->ui.pass) {
            RECT r;
            GetWindowRect(t->ui.pass, &r);
            t->base_pass_width = r.right - r.left;
            t->have_base = true;
            snprintf(detail, sizeof(detail), "基准宽度 %d", t->base_pass_width);
            cn_at_result(t, true, false, lineno, line, detail);
        } else {
            cn_at_result(t, false, false, lineno, line,
                         "save 只支持 width pass base");
        }
        return;
    }

    if (!strcmp(cmd, "select")) {
        char *kind = cn_at_tok(&p);
        char *index = cn_at_tok(&p);
        if (!kind || strcmp(kind, "history") || !index) {
            cn_at_result(t, false, false, lineno, line,
                         "select 只支持 history <行号>");
            return;
        }
        if (!t->ui.list) {
            cn_at_result(t, false, false, lineno, line, "找不到会话列表");
            return;
        }
        int n = (int)SendMessageW(t->ui.list, LB_GETCOUNT, 0, 0);
        int idx = atoi(index);
        if (n <= 0 || idx < 0 || idx >= n) {
            t->list_indeterminate = true;
            cn_at_result(t, false, true, lineno, line, "历史为空，跳过");
            return;
        }
        SendMessageW(t->ui.list, LB_SETCURSEL, idx, 0);
        /* 程序设置选中不会发 LBN_SELCHANGE，补一条让会话页回填。 */
        SendMessageW(cn_at_dialog, WM_COMMAND,
                     MAKEWPARAM(GetDlgCtrlID(t->ui.list), LBN_SELCHANGE),
                     (LPARAM)t->ui.list);
        snprintf(detail, sizeof(detail), "选中第 %d 行（共 %d 行）", idx, n);
        cn_at_result(t, true, false, lineno, line, detail);
        return;
    }

    snprintf(detail, sizeof(detail), "未知命令 \"%s\"", cmd);
    cn_at_result(t, false, false, lineno, line, detail);
}

/* ----------------------------------------------------------------------
 * 脚本执行与对话框钩子。
 */

static bool cn_at_execute(HWND hwnd)
{
    struct cn_test t;
    memset(&t, 0, sizeof(t));
    t.fp = cn_at_fopen_utf8(cn_at_report_path, L"wb");
    if (!t.fp)
        return false;

    /* BOM：Windows 记事本按 UTF-8 打开才不花。 */
    fwrite("\xEF\xBB\xBF", 1, 3, t.fp);

    cn_at_dialog = hwnd;
    cn_at_enum_controls(hwnd, &t.ui);

    fprintf(t.fp, "cn-autotest 配置框 smoke\n");
    fprintf(t.fp, "脚本: %s\n", cn_at_script);
    fprintf(t.fp, "----------------------------------------\n");

    char *text = cn_at_read_file(cn_at_script);
    if (!text) {
        fprintf(t.fp, "[FAIL] 无法读取脚本文件\n");
        t.fail++;
    } else {
        int lineno = 0;
        char *line = text;
        while (line && *line) {
            char *nl = strchr(line, '\n');
            if (nl)
                *nl = '\0';
            lineno++;

            char *s = line;
            while (*s == ' ' || *s == '\t' || *s == '\r')
                s++;
            if (*s && *s != '#')
                cn_at_run_command(&t, lineno, s);

            line = nl ? nl + 1 : NULL;
        }
        sfree(text);
    }

    fprintf(t.fp, "----------------------------------------\n");
    fprintf(t.fp, "通过 %d，失败 %d，跳过 %d\n", t.pass, t.fail, t.skip);
    fprintf(t.fp, "结果: %s\n", t.fail ? "FAIL" : "PASS");
    fclose(t.fp);

    return t.fail == 0;
}

void cn_autotest_dialog_ready(HWND hwnd)
{
    if (!cn_at_active)
        return;
    cn_at_dialog = hwnd;
    SetTimer(hwnd, CN_AT_TIMER_ID, CN_AT_DELAY_MS, NULL);
}

bool cn_autotest_handle_timer(HWND hwnd, UINT_PTR id)
{
    if (!cn_at_active || id != CN_AT_TIMER_ID)
        return false;

    KillTimer(hwnd, CN_AT_TIMER_ID);
    bool ok = cn_at_execute(hwnd);
    /* 结果已落盘；直接结束对话框，绕过未保存改动的确认弹窗。 */
    ShinyEndDialog(hwnd, ok ? 1 : 0);
    return true;
}

bool cn_autotest_active(void)
{
    return cn_at_active;
}

bool cn_autotest_run(Conf *conf, const char *script_path)
{
    cn_at_active = true;
    cn_at_script = dupstr(script_path);
    cn_at_report_path = dupprintf("%s.result.txt", script_path);

    do_config(conf);

    bool ok = true;
    FILE *fp = cn_at_fopen_utf8(cn_at_report_path, L"rb");
    if (!fp) {
        ok = false;
    } else {
        char buf[256];
        while (fgets(buf, sizeof(buf), fp)) {
            if (strstr(buf, "结果: PASS")) {
                ok = true;
                break;
            }
            if (strstr(buf, "结果: FAIL")) {
                ok = false;
                break;
            }
        }
        fclose(fp);
    }

    sfree(cn_at_script);
    sfree(cn_at_report_path);
    cn_at_script = NULL;
    cn_at_report_path = NULL;
    cn_at_active = false;

    return ok;
}
