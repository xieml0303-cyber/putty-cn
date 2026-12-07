/*
 * window.c - the PuTTY(tel)/pterm main program, which runs a PuTTY
 * terminal emulator and backend in a window.
 */

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <time.h>
#include <limits.h>
#include <assert.h>
#include <wchar.h>

#define COMPILE_MULTIMON_STUBS

#include "putty.h"
#include "ssh.h"
#include "terminal.h"
#include "storage.h"
#include "putty-rc.h"
#include "security-api.h"
#include "win-gui-seat.h"
#include "tree234.h"
#include "sftpxfer.h"

#ifdef NO_MULTIMON
#include <multimon.h>
#endif

#include <imm.h>
#include <commctrl.h>
#include <richedit.h>
#include <mmsystem.h>

/*
 * cn: 内部字符串统一是 UTF-8，而 Win32 的文本接口分 A/W 两版 —— A 版按
 * 进程代码页（本机 936）解释字节，UTF-8 中文进去就是乱码。所以凡是从
 * 内部字符串直接喂给系统对象的（菜单、消息框），都必须在这里显式转成
 * 宽字符。三个 helper 都是「转换 -> 调 W 版 -> 释放」，不留悬垂缓冲。
 */
static wchar_t *cn_w(const char *s)
{
    return s ? dup_mb_to_wc(CP_UTF8, s) : NULL;
}

static void cn_append_menu(HMENU menu, UINT flags, UINT_PTR id,
                           const char *text)
{
    wchar_t *w = cn_w(text);
    AppendMenuW(menu, flags, id, w);
    sfree(w);
}

static void cn_insert_menu(HMENU menu, UINT item, UINT flags, UINT_PTR id,
                           const char *text)
{
    wchar_t *w = cn_w(text);
    InsertMenuW(menu, item, flags, id, w);
    sfree(w);
}

static int cn_message_box(HWND hwnd, const char *text, const char *title,
                          UINT type)
{
    wchar_t *wt = cn_w(text), *wc = cn_w(title);
    int ret = MessageBoxW(hwnd, wt, wc, type);
    sfree(wt);
    sfree(wc);
    return ret;
}

/* From MSDN: In the WM_SYSCOMMAND message, the four low-order bits of
 * wParam are used by Windows, and should be masked off, so we shouldn't
 * attempt to store information in them. Hence all these identifiers have
 * the low 4 bits clear. Also, identifiers should < 0xF000. */

#define IDM_SHOWLOG   0x0010
#define IDM_NEWSESS   0x0020
#define IDM_DUPSESS   0x0030
#define IDM_RESTART   0x0040
#define IDM_RECONF    0x0050
#define IDM_CLRSB     0x0060
#define IDM_RESET     0x0070
#define IDM_HELP      0x0140
#define IDM_ABOUT     0x0150
#define IDM_SAVEDSESS 0x0160
#define IDM_COPYALL   0x0170
#define IDM_FULLSCREEN  0x0180
#define IDM_COPY      0x0190
#define IDM_PASTE     0x01A0
#define IDM_XFER      0x01B0
/*
 * cn: 会话窗口「会话日志」子菜单下的两项。原先日志只能靠启动前在配置框
 * 里开，会话中途想开想停都没入口，这两个 ID 补上运行时的开关。
 */
#define IDM_LOGSTART  0x01C0
#define IDM_LOGSTOP   0x01D0
#define IDM_SPECIALSEP 0x0200

/*
 * cn: 本地功能键框架（2026-11-20）。
 *
 * 带修饰键的 F1-F12 可绑到本地动作；纯 F 键仍原样发给远程端。
 * 下面三个是「额外新增」的动作 —— 菜单里没有入口，只能由功能键触发。
 *
 * ID 必须取 16 的倍数：WM_COMMAND/WM_SYSCOMMAND 分发用
 * `switch (wParam & ~0xF)`，低 4 位会被清掉，非 16 倍数会串到同一分支。
 */
#define IDM_COPYSESSION   0x0210
#define IDM_SCROLLTOP     0x0220
#define IDM_SCROLLBOTTOM  0x0230

/*
 * cn: F 键本地快捷键绑定（2026-11-26 起随会话保存）。
 *
 * 原来这里是硬编码的 static unsigned cn_fkey_action[12][4]，改键位必须
 * 改源码重编译；现在 12 个 F 键各自对应一个 Conf 整数键（CONF_fkey_f1..
 * f12），下拉框改完写进 Conf，保存会话即落盘，重开自动加载。
 *
 * 修饰键列一并取消：原表四列里 Ctrl/Shift/Ctrl+Shift 全为 0（从未绑过），
 * 实际绑定都在无修饰列，所以只保留无修饰这一列，带修饰键的组合一律放行
 * 给远程端，与改动前的实际行为完全一致。Alt+F1-F12 仍是远程功能键入口。
 */
static const int cn_fkey_conf_keys[12] = {
    CONF_fkey_f1,  CONF_fkey_f2,  CONF_fkey_f3,  CONF_fkey_f4,
    CONF_fkey_f5,  CONF_fkey_f6,  CONF_fkey_f7,  CONF_fkey_f8,
    CONF_fkey_f9,  CONF_fkey_f10, CONF_fkey_f11, CONF_fkey_f12,
};

/*
 * 把 Conf 里存的动作编码翻译成 WM_SYSCOMMAND 的菜单命令 ID。
 * 编码值本身不依赖菜单 ID 的具体数字，将来菜单重排只需改这张表；
 * 返回 0 表示未绑定或编码不认识，调用方原样放行该按键。
 */
static unsigned cn_fkey_action_to_idm(int action)
{
    switch (action) {
      case CN_FKEY_NEWSESS:     return IDM_NEWSESS;
      case CN_FKEY_RESTART:     return IDM_RESTART;
      case CN_FKEY_LOGSTART:    return IDM_LOGSTART;
      case CN_FKEY_LOGSTOP:     return IDM_LOGSTOP;
      case CN_FKEY_RESET:       return IDM_RESET;
      case CN_FKEY_FULLSCREEN:  return IDM_FULLSCREEN;
      case CN_FKEY_COPYALL:     return IDM_COPYALL;
      case CN_FKEY_XFER:        return IDM_XFER;
      case CN_FKEY_COPYSESSION: return IDM_COPYSESSION;
      case CN_FKEY_SCROLLTOP:   return IDM_SCROLLTOP;
      case CN_FKEY_SCROLLBOTTOM:return IDM_SCROLLBOTTOM;
      case CN_FKEY_SHOWLOG:     return IDM_SHOWLOG;
      case CN_FKEY_DUPSESS:     return IDM_DUPSESS;
      case CN_FKEY_CLRSB:       return IDM_CLRSB;
      case CN_FKEY_RECONF:      return IDM_RECONF;
      default:                  return 0;
    }
}

/*
 * cn: 菜单括号里的快捷键提示（2026-12-01）。
 *
 * 原菜单项写作「新会话(&W)」—— 括号里的 &W 是 Alt 助记符。主人要求
 * 已绑定 F 键的项目把括号换成实际键位，如「新会话(F1)」。没绑定的
 * 项目保留原字母助记符，Alt+字母 照常可用。
 *
 * 这里从 Conf 反查：对每个菜单动作找当前绑到它的 F 键（取最小的那个
 * F 号，正常配置下每个动作只会绑一个）。改键位后重设菜单文字即可
 * 实时联动。
 */
static const char *cn_fkey_label(int n)
{
    static const char *labels[12] = {
        "F1", "F2", "F3", "F4", "F5", "F6",
        "F7", "F8", "F9", "F10", "F11", "F12"
    };
    return (n >= 0 && n < 12) ? labels[n] : "";
}

/*
 * 返回 action 当前绑定的 F 键标签；未绑定返回 NULL。
 * 一个动作理论上可被多个 F 键绑到，取编号最小的一个作为菜单提示。
 */
static const char *cn_action_fkey_label(Conf *conf, int action)
{
    for (int i = 0; i < 12; i++)
        if (conf_get_int(conf, cn_fkey_conf_keys[i]) == action)
            return cn_fkey_label(i);
    return NULL;
}

/*
 * 把菜单项文字里的 (&X) / (X) 替换成实际 F 键提示。
 * 返回新分配的字符串，调用方负责 sfree；没有 F 键绑定时返回 NULL，
 * 表示调用方应保留原文（含 Alt 助记符）。
 *
 * 识别两种写法：(&W)（有 Alt 助记符）与不带 & 的括号。只替换最后
 * 一个 "(..." 到 ')' 的片段，菜单文字里只有一个括号提示。
 */
static char *cn_menu_text_with_fkey(const char *text, const char *fkey)
{
    const char *open, *close;
    size_t prefix_len;

    if (!fkey || !*fkey || !text)
        return NULL;
    open = strrchr(text, '(');
    if (!open)
        return NULL;
    close = strchr(open, ')');
    if (!close)
        return NULL;
    prefix_len = (size_t)(open - text);
    return dupprintf("%.*s(%s)", (int)prefix_len, text, fkey);
}

/*
 * 重设一个菜单项的文字：有 F 键就换成键位提示，否则恢复原始文字。
 * 用 SetMenuItemInfoW 只改 MIIM_STRING —— 绝不能碰 MIIM_STATE，否则
 * 在线/离线的置灰状态会被覆盖（ModifyMenu 的 MF_ENABLED 就会干这事）。
 */
static void cn_set_menu_item_text(HMENU menu, UINT id, const char *original,
                                  Conf *conf)
{
    static const struct { unsigned idm; int action; } idm_actions[] = {
        { IDM_NEWSESS, CN_FKEY_NEWSESS },
        { IDM_RESTART, CN_FKEY_RESTART },
        { IDM_LOGSTART, CN_FKEY_LOGSTART },
        { IDM_LOGSTOP, CN_FKEY_LOGSTOP },
        { IDM_RESET, CN_FKEY_RESET },
        { IDM_FULLSCREEN, CN_FKEY_FULLSCREEN },
        { IDM_COPYALL, CN_FKEY_COPYALL },
        { IDM_XFER, CN_FKEY_XFER },
        { IDM_COPYSESSION, CN_FKEY_COPYSESSION },
        { IDM_SCROLLTOP, CN_FKEY_SCROLLTOP },
        { IDM_SCROLLBOTTOM, CN_FKEY_SCROLLBOTTOM },
        { IDM_SHOWLOG, CN_FKEY_SHOWLOG },
        { IDM_DUPSESS, CN_FKEY_DUPSESS },
        { IDM_CLRSB, CN_FKEY_CLRSB },
        { IDM_RECONF, CN_FKEY_RECONF },
    };
    int action = 0;
    const char *fkey = NULL;
    char *text;
    wchar_t *w;
    MENUITEMINFOW mii;

    for (size_t i = 0; i < lenof(idm_actions); i++)
        if (idm_actions[i].idm == id) {
            action = idm_actions[i].action;
            break;
        }
    fkey = cn_action_fkey_label(conf, action);
    text = fkey ? cn_menu_text_with_fkey(original, fkey) : NULL;
    w = cn_w(text ? text : original);
    if (w) {
        memset(&mii, 0, sizeof(mii));
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_STRING;
        mii.dwTypeData = w;
        mii.cch = (UINT)wcslen(w);
        SetMenuItemInfoW(menu, id, FALSE, &mii);
        sfree(w);
    }
    if (text)
        sfree(text);
}

/*
 * 按当前 Conf 重设所有相关菜单项的括号提示。菜单刚建好时调一次，
 * 「会话设置 → 应用」后再调一次 —— 后者由 reconfig_apply 保证键位改动
 * 当场反映到菜单文字上，不用重开窗口。
 */
static void cn_sync_fkey_menu_labels(WinGuiSeat *wgs)
{
    if (!wgs->conf)
        return;

    if (wgs->menu_session) {
        cn_set_menu_item_text(wgs->menu_session, IDM_NEWSESS,
                              "新会话(&W)...", wgs->conf);
        cn_set_menu_item_text(wgs->menu_session, IDM_RECONF,
                              "会话设置(&G)...", wgs->conf);
        cn_set_menu_item_text(wgs->menu_session, IDM_RESTART,
                              "重启会话(&R)", wgs->conf);
        cn_set_menu_item_text(wgs->menu_session, IDM_XFER,
                              "文件传输(&F)...", wgs->conf);
    }
    if (wgs->menu_log) {
        cn_set_menu_item_text(wgs->menu_log, IDM_LOGSTART,
                              "开始记录日志(&S)", wgs->conf);
        cn_set_menu_item_text(wgs->menu_log, IDM_LOGSTOP,
                              "停止记录日志(&T)", wgs->conf);
    }
    if (wgs->menu_func) {
        cn_set_menu_item_text(wgs->menu_func, IDM_SHOWLOG,
                              "事件日志(&E)", wgs->conf);
        cn_set_menu_item_text(wgs->menu_func, IDM_COPYALL,
                              "全部复制到剪贴板(&O)", wgs->conf);
        cn_set_menu_item_text(wgs->menu_func, IDM_RESET,
                              "清屏(&T)", wgs->conf);
        cn_set_menu_item_text(wgs->menu_func, IDM_CLRSB,
                              "清空回滚内容(&L)", wgs->conf);
    }
    for (size_t i = 0; i < lenof(wgs->popup_menus); i++) {
        HMENU m = wgs->popup_menus[i].menu;
        if (!m)
            continue;
        cn_set_menu_item_text(m, IDM_CLRSB, "清空回滚内容(&L)", wgs->conf);
        cn_set_menu_item_text(m, IDM_FULLSCREEN, "全屏(&F)", wgs->conf);
    }
}

#define IDM_SPECIAL_MIN 0x0400
#define IDM_SPECIAL_MAX 0x0800

#define IDM_SAVED_MIN 0x1000
#define IDM_SAVED_MAX 0x5000
#define MENU_SAVED_STEP 16
/* Maximum number of sessions on saved-session submenu */
#define MENU_SAVED_MAX ((IDM_SAVED_MAX-IDM_SAVED_MIN) / MENU_SAVED_STEP)

#define WM_IGNORE_CLIP (WM_APP + 2)
#define WM_FULLSCR_ON_MAX (WM_APP + 3)
#define WM_GOT_CLIPDATA (WM_APP + 4)
#define WM_OUTLINE_HINT (WM_APP + 6)

/* Needed for Chinese support and apparently not always defined. */
#ifndef VK_PROCESSKEY
#define VK_PROCESSKEY 0xE5
#endif

/* Mouse wheel support. */
#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A           /* not defined in earlier SDKs */
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E          /* not defined in earlier SDKs */
#endif
#ifndef WHEEL_DELTA
#define WHEEL_DELTA 120
#endif

/* DPI awareness support */
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#define WM_DPICHANGED_BEFOREPARENT 0x02E2
#define WM_DPICHANGED_AFTERPARENT 0x02E3
#define WM_GETDPISCALEDSIZE 0x02E4
#endif

/* VK_PACKET, used to send Unicode characters in WM_KEYDOWNs */
#ifndef VK_PACKET
#define VK_PACKET 0xE7
#endif

static Mouse_Button translate_button(WinGuiSeat *wgs, Mouse_Button button);
static void show_mouseptr(WinGuiSeat *wgs, bool show);
static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
static void restore_drag_full_on_startup(void);
static int TranslateKey(WinGuiSeat *wgs, UINT message, WPARAM wParam,
                        LPARAM lParam, unsigned char *output);

/*
 * cn: F 键本地快捷键拦截。返回 true 表示已消费，按键不再发远程。
 *
 * 2026-11-26 起绑定值从会话 Conf 读取（CONF_fkey_f1..f12），随会话保存；
 * Alt+F1-F12 一律放行给 TranslateKey 生成远程功能键序列。
 *
 * 修饰键（Ctrl/Shift/Ctrl+Shift）组合一律放行：原实现里这些列从未绑过，
 * 放行与改动前行为一致。只在 KEYDOWN 触发一次，KEYUP 直接放行。
 */
static bool cn_try_local_fkey(WinGuiSeat *wgs, UINT message, WPARAM wParam,
                              LPARAM lParam)
{
    HWND hwnd;
    int fkey;
    unsigned action;

    if (wParam < VK_F1 || wParam > VK_F12)
        return false;
    if (message != WM_KEYDOWN && message != WM_SYSKEYDOWN)
        return false;
    if (HIWORD(lParam) & KF_UP)
        return false;

    fkey = (int)(wParam - VK_F1);

    /* Alt 键按下（含 AltGr）时不拦：Alt+F1-F12 是远程功能键的触发方式 */
    if ((GetKeyState(VK_MENU) & 0x80) || (GetKeyState(VK_RMENU) & 0x80))
        return false;

    /* 带 Ctrl/Shift 的组合放行：会话配置只管无修饰的纯 F 键 */
    if ((GetKeyState(VK_CONTROL) & 0x80) || (GetKeyState(VK_SHIFT) & 0x80))
        return false;

    action = cn_fkey_action_to_idm(conf_get_int(wgs->conf,
                                                cn_fkey_conf_keys[fkey]));
    if (!action)
        return false;                /* 未绑定：原样放行（含其自动重复） */

    /* 已绑定：自动重复事件吞掉但不重复投递，只有首次按下触发一次 */
    hwnd = wgs->term_hwnd;
    if (!(HIWORD(lParam) & KF_REPEAT))
        PostMessage(hwnd, WM_SYSCOMMAND, action, 0);
    return true;
}

static void init_palette(WinGuiSeat *wgs);
static void init_fonts(WinGuiSeat *wgs, int, int);
static void init_dpi_info(WinGuiSeat *wgs);
static void another_font(WinGuiSeat *wgs, int);
static void deinit_fonts(WinGuiSeat *wgs);
static void set_input_locale(WinGuiSeat *wgs, HKL);
static void update_savedsess_menu(WinGuiSeat *wgs);
static void init_winfuncs(void);

static bool is_full_screen(WinGuiSeat *wgs);
static void make_full_screen(WinGuiSeat *wgs);
static void clear_full_screen(WinGuiSeat *wgs);
static void flip_full_screen(WinGuiSeat *wgs);
static void process_clipdata(WinGuiSeat *wgs, HGLOBAL clipdata, bool unicode);
static void setup_clipboards(Terminal *, Conf *);

/* Window layout information */
static void reset_window(WinGuiSeat *wgs, int reinit);

static void flash_window(WinGuiSeat *wgs, int mode);
static void sys_cursor_update(WinGuiSeat *wgs);
static bool get_fullscreen_rect(WinGuiSeat *wgs, RECT *ss);
static bool get_workingarea_rect(WinGuiSeat *wgs, RECT *ss);

static void conf_cache_data(WinGuiSeat *wgs);

static struct sesslist sesslist;       /* for saved-session menu */

enum MONITOR_DPI_TYPE { MDT_EFFECTIVE_DPI, MDT_ANGULAR_DPI, MDT_RAW_DPI, MDT_DEFAULT };
DECL_WINDOWS_FUNCTION(static, BOOL, GetMonitorInfoA, (HMONITOR, LPMONITORINFO));
DECL_WINDOWS_FUNCTION(static, HMONITOR, MonitorFromPoint, (POINT, DWORD));
DECL_WINDOWS_FUNCTION(static, HMONITOR, MonitorFromWindow, (HWND, DWORD));
DECL_WINDOWS_FUNCTION(static, HRESULT, GetDpiForMonitor, (HMONITOR hmonitor, enum MONITOR_DPI_TYPE dpiType, UINT *dpiX, UINT *dpiY));
DECL_WINDOWS_FUNCTION(static, HRESULT, GetSystemMetricsForDpi, (int nIndex, UINT dpi));
DECL_WINDOWS_FUNCTION(static, HRESULT, AdjustWindowRectExForDpi, (LPRECT lpRect, DWORD dwStyle, BOOL bMenu, DWORD dwExStyle, UINT dpi));

static UINT wm_mousewheel = WM_MOUSEWHEEL;

struct WinGuiSeatListNode wgslisthead = {
    .next = &wgslisthead, .prev = &wgslisthead,
};

#define IS_HIGH_VARSEL(wch1, wch2) \
    ((wch1) == 0xDB40 && ((wch2) >= 0xDD00 && (wch2) <= 0xDDEF))
#define IS_LOW_VARSEL(wch) \
    (((wch) >= 0x180B && (wch) <= 0x180D) || /* MONGOLIAN FREE VARIATION SELECTOR */ \
     ((wch) >= 0xFE00 && (wch) <= 0xFE0F)) /* VARIATION SELECTOR 1-16 */

static bool wintw_setup_draw_ctx(TermWin *);
static void wintw_draw_text(TermWin *, int x, int y, wchar_t *text, int len,
                            unsigned long attrs, int lattrs, truecolour tc);
static void wintw_draw_cursor(TermWin *, int x, int y, wchar_t *text, int len,
                              unsigned long attrs, int lattrs, truecolour tc);
static void wintw_draw_trust_sigil(TermWin *, int x, int y);
static int wintw_char_width(TermWin *, int uc);
static void wintw_free_draw_ctx(TermWin *);
static void wintw_set_cursor_pos(TermWin *, int x, int y);
static void wintw_set_raw_mouse_mode(TermWin *, bool enable);
static void wintw_set_raw_mouse_mode_pointer(TermWin *, bool enable);
static void wintw_set_scrollbar(TermWin *, int total, int start, int page);
static void wintw_bell(TermWin *, int mode);
static void wintw_clip_write(
    TermWin *, int clipboard, wchar_t *text, int *attrs,
    truecolour *colours, int len, bool must_deselect);
static void wintw_clip_request_paste(TermWin *, int clipboard);
static void wintw_refresh(TermWin *);
static void wintw_request_resize(TermWin *, int w, int h);
static void wintw_set_title(TermWin *, const char *title, int codepage);
static void wintw_set_icon_title(TermWin *, const char *icontitle,
                                 int codepage);
static void wintw_set_minimised(TermWin *, bool minimised);
static void wintw_set_maximised(TermWin *, bool maximised);
static void wintw_move(TermWin *, int x, int y);
static void wintw_set_zorder(TermWin *, bool top);
static void wintw_palette_set(TermWin *, unsigned, unsigned, const rgb *);
static void wintw_palette_get_overrides(TermWin *, Terminal *);
static void wintw_unthrottle(TermWin *win, size_t bufsize);

static const TermWinVtable windows_termwin_vt = {
    .setup_draw_ctx = wintw_setup_draw_ctx,
    .draw_text = wintw_draw_text,
    .draw_cursor = wintw_draw_cursor,
    .draw_trust_sigil = wintw_draw_trust_sigil,
    .char_width = wintw_char_width,
    .free_draw_ctx = wintw_free_draw_ctx,
    .set_cursor_pos = wintw_set_cursor_pos,
    .set_raw_mouse_mode = wintw_set_raw_mouse_mode,
    .set_raw_mouse_mode_pointer = wintw_set_raw_mouse_mode_pointer,
    .set_scrollbar = wintw_set_scrollbar,
    .bell = wintw_bell,
    .clip_write = wintw_clip_write,
    .clip_request_paste = wintw_clip_request_paste,
    .refresh = wintw_refresh,
    .request_resize = wintw_request_resize,
    .set_title = wintw_set_title,
    .set_icon_title = wintw_set_icon_title,
    .set_minimised = wintw_set_minimised,
    .set_maximised = wintw_set_maximised,
    .move = wintw_move,
    .set_zorder = wintw_set_zorder,
    .palette_set = wintw_palette_set,
    .palette_get_overrides = wintw_palette_get_overrides,
    .unthrottle = wintw_unthrottle,
};

static HICON trust_icon = INVALID_HANDLE_VALUE;

const bool share_can_be_downstream = true;
const bool share_can_be_upstream = true;

static bool is_utf8(WinGuiSeat *wgs)
{
    return wgs->ucsdata.line_codepage == CP_UTF8;
}

static bool win_seat_is_utf8(Seat *seat)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    return is_utf8(wgs);
}

static char *win_seat_get_ttymode(Seat *seat, const char *mode)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    return term_get_ttymode(wgs->term, mode);
}

static StripCtrlChars *win_seat_stripctrl_new(
    Seat *seat, BinarySink *bs_out, SeatInteractionContext sic)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    return stripctrl_new_term(bs_out, false, 0, wgs->term);
}

static size_t win_seat_output(
    Seat *seat, SeatOutputType type, const void *, size_t);
static bool win_seat_eof(Seat *seat);
static SeatPromptResult win_seat_get_userpass_input(Seat *seat, prompts_t *p);
static void win_seat_notify_remote_exit(Seat *seat);
static void win_seat_notify_session_started(Seat *seat);
static void cn_set_offline_title(WinGuiSeat *wgs);
/* cn: 离线变暗覆盖层的开关与尺寸同步（实现见下方 hinst 之后）。 */
static void cn_set_dim(WinGuiSeat *wgs, bool dim);
static void cn_dim_sync_size(WinGuiSeat *wgs);
/*
 * cn: 主菜单栏两项运行态开关的置灰同步。定义在 close_session 之前，
 * 但 start_backend 比它们更早调用，故先声明。
 */
static void cn_sync_session_menus(WinGuiSeat *wgs);
static void cn_sync_log_menu(WinGuiSeat *wgs);
static void win_seat_connection_fatal(Seat *seat, const char *msg);
static void win_seat_nonfatal(Seat *seat, const char *msg);
static void win_seat_update_specials_menu(Seat *seat);
static void win_seat_set_busy_status(Seat *seat, BusyStatus status);
static void win_seat_set_trust_status(Seat *seat, bool trusted);
static bool win_seat_can_set_trust_status(Seat *seat);
static bool win_seat_get_cursor_position(Seat *seat, int *x, int *y);
static bool win_seat_get_window_pixel_size(Seat *seat, int *x, int *y);

static const SeatVtable win_seat_vt = {
    .output = win_seat_output,
    .eof = win_seat_eof,
    .sent = nullseat_sent,
    .banner = nullseat_banner_to_stderr,
    .get_userpass_input = win_seat_get_userpass_input,
    .notify_session_started = win_seat_notify_session_started,
    .notify_remote_exit = win_seat_notify_remote_exit,
    .notify_remote_disconnect = nullseat_notify_remote_disconnect,
    .connection_fatal = win_seat_connection_fatal,
    .nonfatal = win_seat_nonfatal,
    .update_specials_menu = win_seat_update_specials_menu,
    .get_ttymode = win_seat_get_ttymode,
    .set_busy_status = win_seat_set_busy_status,
    .confirm_ssh_host_key = win_seat_confirm_ssh_host_key,
    .confirm_weak_crypto_primitive = win_seat_confirm_weak_crypto_primitive,
    .confirm_weak_cached_hostkey = win_seat_confirm_weak_cached_hostkey,
    .prompt_descriptions = win_seat_prompt_descriptions,
    .is_utf8 = win_seat_is_utf8,
    .echoedit_update = nullseat_echoedit_update,
    .get_display = nullseat_get_display,
    .get_windowid = nullseat_get_windowid,
    .get_window_pixel_size = win_seat_get_window_pixel_size,
    .stripctrl_new = win_seat_stripctrl_new,
    .set_trust_status = win_seat_set_trust_status,
    .can_set_trust_status = win_seat_can_set_trust_status,
    .has_mixed_input_stream = nullseat_has_mixed_input_stream_yes,
    .verbose = nullseat_verbose_yes,
    .interactive = nullseat_interactive_yes,
    .get_cursor_position = win_seat_get_cursor_position,
};

static void start_backend(WinGuiSeat *wgs)
{
    const struct BackendVtable *vt;
    char *error, *realhost;
    int i;

    wgs->cmdline_get_passwd_state = cmdline_get_passwd_input_state_new;

    vt = backend_vt_from_conf(wgs->conf);

    seat_set_trust_status(&wgs->seat, true);
    error = backend_init(vt, &wgs->seat, &wgs->backend, wgs->logctx, wgs->conf,
                         conf_get_str(wgs->conf, CONF_host),
                         conf_get_int(wgs->conf, CONF_port),
                         &realhost,
                         conf_get_bool(wgs->conf, CONF_tcp_nodelay),
                         conf_get_bool(wgs->conf, CONF_tcp_keepalives));
    if (error) {
        char *str = dupprintf("%s 错误", appname);
        char *msg;
        if (cmdline_tooltype & TOOLTYPE_NONNETWORK) {
            /* Special case for pterm. */
            msg = dupprintf("无法打开终端:\n%s", error);
        } else {
            msg = dupprintf("无法连接到 %s\n%s",
                            conf_dest(wgs->conf), error);
        }
        sfree(error);
        /*
         * cn: 连接发起即失败（网络不通等）：先把标题切到「已离线」
         * 再弹错误框——弹框期间标题终态可见，避免停在程序名上造成
         * 「卡在连接中」的错觉。窗口随后退出（原行为）。
         */
        cn_set_offline_title(wgs);
        cn_message_box(NULL, msg, str, MB_ICONERROR | MB_OK);
        sfree(str);
        sfree(msg);
        exit(0);
    }
    /*
     * Under the serial backend the port box holds a baud rate, not a
     * port number, and realhost is already the CONF host.
     */
    sfree(wgs->title_hostname);   /* 重启会话会再进这里，避免泄漏 */
    wgs->title_hostname = dupstr(realhost);
    wgs->title_port = conf_get_int(wgs->conf, CONF_protocol) ==
                      PROT_SERIAL ? 0 : conf_get_int(wgs->conf, CONF_port);
    /*
     * cn: 新一次连接，登录提示的切换机会要重新给。重启会话会再走
     * 一遍本函数，不复位的话第二次连接永远停在「正在连接...」。
     */
    wgs->title_switched_online = false;

    /*
     * cn: 标题栏三态。backend_init 只表示连接已发起，SSH 还在握手，
     * 此时显示「正在连接...」；只有后端声明不会发 session_started
     * 通知（Telnet/串口等无握手的协议，连上即在线），才在此直接
     * 切「（在线）」。SSH 等到 win_seat_notify_session_started 里
     * 再切，见下方注释。
     */
    if (vt->flags & BACKEND_NOTIFIES_SESSION_START) {
        char *connecting = conf_get_int(wgs->conf, CONF_protocol) ==
            PROT_SERIAL ? dupcat(wgs->title_hostname, "（正在连接...）", NULL)
            : dupprintf("%s：%d（正在连接...）", wgs->title_hostname,
                        wgs->title_port);
        win_set_title(&wgs->termwin, connecting, CP_UTF8);
        sfree(connecting);
    } else {
        term_setup_window_titles(wgs->term, realhost, wgs->title_port);
    }
    sfree(realhost);

    /*
     * Connect the terminal to the backend for resize purposes.
     */
    term_provide_backend(wgs->term, wgs->backend);

    /*
     * Set up a line discipline.
     */
    wgs->ldisc = ldisc_create(wgs->conf, wgs->term, wgs->backend, &wgs->seat);

    /*
     * Destroy the Restart Session menu item. (This will return
     * failure if it's already absent, as it will be the very first
     * time we call this function. We ignore that, because as long
     * as the menu item ends up not being there, we don't care
     * whether it was us who removed it or not!)
     */
    for (i = 0; i < lenof(wgs->popup_menus); i++) {
        DeleteMenu(wgs->popup_menus[i].menu, IDM_RESTART, MF_BYCOMMAND);
    }

    wgs->session_closed = false;

    /*
     * cn: 重新连上（含首次连接）就撤销离线变暗，终端恢复正常亮度。
     * 首次连接时覆盖层还不存在，cn_set_dim 内部会直接返回。
     */
    cn_set_dim(wgs, false);

    /*
     * cn: 连接建立后主菜单栏两项要切到在线态 —— 「重启会话」置灰
     * （在线重启没意义），「开始记录日志」放开（有会话可记了）。
     * 重启路径也走这里，所以离线期间置灰的那两项会被重新算一遍。
     */
    cn_sync_session_menus(wgs);
    cn_sync_log_menu(wgs);
}

/*
 * cn: 把标题栏切到离线终态。凡是即将弹模态框（致命错误、连接关闭
 * 通知）或会话关闭的路径都必须先调它——MessageBox 是模态的，会把
 * 后续代码一直堵到用户点确认，标题若放在弹框之后，弹框期间就还
 * 停在「正在连接...」/「（在线）」，状态反而要等点掉弹窗才更新。
 */
static void cn_set_offline_title(WinGuiSeat *wgs)
{
    const char *host = conf_get_str(wgs->conf, CONF_host);
    int port = conf_get_int(wgs->conf, CONF_port);
    int serial = conf_get_int(wgs->conf, CONF_protocol) == PROT_SERIAL;
    char *newtitle;

    if (host && *host) {
        if (port > 0 && !serial)
            newtitle = dupprintf("%s：%d（已离线）", host, port);
        else
            newtitle = dupcat(host, "（已离线）", NULL);
    } else {
        newtitle = dupprintf("%s (已断开)", appname);
    }
    win_set_icon_title(&wgs->termwin, newtitle, CP_UTF8);
    win_set_title(&wgs->termwin, newtitle, CP_UTF8);
    sfree(newtitle);

    /*
     * cn: 标题一旦落到「已离线」，终端整体也压暗一档 —— 所有离线
     * 路径（致命错误、连接关闭、远端退出）都汇聚到本函数，挂在这里
     * 就不会漏。重连成功时由 start_backend 撤销，见 cn_set_dim。
     */
    cn_set_dim(wgs, true);
}

/*
 * cn: 「会话」菜单里两项运行态开关的置灰同步（2026-11-09 主人要求）。
 *
 * 两个函数都是「按当前真实状态重算一遍」，调用点散落在菜单构建、
 * 连接建立、会话关闭、日志开关之后，因此必须可重复调用、不依赖调用
 * 顺序 —— 唯一的前提是 menu_session / menu_log 已经建好，没建就直接
 * 返回（菜单构建过程中那两个函数会在建好之后才被调）。
 *
 * 「重启会话」看 backend 是否还在：在线时重启没有意义，置灰。
 * 「会话日志」两项看 LogContext 里的 logtype：这是运行态，conf 里那个
 * 可能是用户配置的旧值，与「此刻是否正在写文件」未必一致。
 */
static void cn_sync_session_menus(WinGuiSeat *wgs)
{
    if (!wgs->menu_session)
        return;
    EnableMenuItem(wgs->menu_session, IDM_RESTART, MF_BYCOMMAND |
                   (wgs->backend ? MF_GRAYED : MF_ENABLED));

    /*
     * cn: 文件传输入口必须跟连接状态走。原先只在菜单构建时算一次
     * can_xfer，而构建发生在 start_backend 之前（backend 必为 NULL），
     * 结果 SSH 在线时菜单项也一直灰着（2026-11-21 主人报告的存量 bug，
     * 从 cn4 初始快照就存在）。挂进本函数后，连接建立/关闭的既有
     * 同步调用点会自动点亮/置灰。条件与构建时一致：SSH 且在线。
     * F10 快捷键不经过菜单置灰，离线误按由分发侧的错误弹窗兜底。
     */
    EnableMenuItem(wgs->menu_session, IDM_XFER, MF_BYCOMMAND |
                   ((wgs->backend != NULL &&
                     conf_get_int(wgs->conf, CONF_protocol) == PROT_SSH)
                        ? MF_ENABLED : MF_GRAYED));
}

static void cn_sync_log_menu(WinGuiSeat *wgs)
{
    bool active;

    if (!wgs->menu_log)
        return;

    active = wgs->logctx && log_get_logtype(wgs->logctx) > 0;

    /*
     * 离线（backend 已销毁）时两个都不给点：没有会话可记，也没有
     * 连接可以开始记。重新连上后由 start_backend 里的同步重新放开。
     */
    EnableMenuItem(wgs->menu_log, IDM_LOGSTART, MF_BYCOMMAND |
                   (!active && wgs->backend ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(wgs->menu_log, IDM_LOGSTOP, MF_BYCOMMAND |
                   (active ? MF_ENABLED : MF_GRAYED));
}

/*
 * cn: 弹一条会话窗口轻提示。
 *
 * 菜单里的「重启会话 / 开始记录日志 / 停止记录日志」执行完，界面上的
 * 变化并不显眼 —— 菜单项只是置灰 / 放开，日志开始写盘更是看不见。
 * 给一句即时确认，用户才知道刚才那下真生效了。
 *
 * 居中于客户区正中央（2026-11-14 主人指示）：终端里中上部的旧输出被
 * 短暂盖一下没有关系，1.5 秒后自己散开；居中比贴边更显眼。
 *
 * 没有窗口句柄（无界面环境 / 注释里的自检路径）时直接返回，
 * cn_toast_show 内部也会拦一道，这里提前退出只是为了少算几次字符串
 * 转换。
 */
static void cn_toast_notify(WinGuiSeat *wgs, const char *text)
{
    if (!wgs || !wgs->term_hwnd)
        return;
    cn_toast_show(&wgs->toast, wgs->term_hwnd, NULL,
                  CN_TOAST_CENTER, 0, text);
}

static void close_session(void *vctx)
{
    WinGuiSeat *wgs = (WinGuiSeat *)vctx;
    int i;

    wgs->session_closed = true;

    /*
     * cn: 断开后的标题与 term_setup_window_titles 的在线格式严格同源
     * （细节见 cn_set_offline_title）。直接从 conf 重拼而不是改写当前
     * 标题，这样即使用户中途改过主机名也拿最新值。
     */
    cn_set_offline_title(wgs);

    if (wgs->ldisc) {
        ldisc_free(wgs->ldisc);
        wgs->ldisc = NULL;
    }
    if (wgs->backend) {
        backend_free(wgs->backend);
        wgs->backend = NULL;
        term_provide_backend(wgs->term, NULL);
        seat_update_specials_menu(&wgs->seat);
    }

    /*
     * Show the Restart Session menu item. Do a precautionary
     * delete first to ensure we never end up with more than one.
     */
    for (i = 0; i < lenof(wgs->popup_menus); i++) {
        DeleteMenu(wgs->popup_menus[i].menu, IDM_RESTART, MF_BYCOMMAND);
        cn_insert_menu(wgs->popup_menus[i].menu, IDM_DUPSESS,
                   MF_BYCOMMAND | MF_ENABLED, IDM_RESTART, "重启会话(&R)");
        /* 括号提示按当前键位动态覆盖（断线重连后会重建这一项）。 */
        cn_set_menu_item_text(wgs->popup_menus[i].menu, IDM_RESTART,
                              "重启会话(&R)", wgs->conf);
    }

    /*
     * cn: 主菜单栏那两项也要跟着切到离线态 —— 「重启会话」放开，
     * 「开始记录日志」置灰（没连接可记）。
     *
     * 会话断了就把日志收尾：光 logfclose 不够，LogContext 里的 logtype
     * 仍是原值，菜单会以为还在记（「停止」亮着、「开始」灰着），而且
     * 一旦重启后继续有流量，logwrite 发现 state 是 L_CLOSED 会自动
     * 重新 fopen —— 用户明明已经断开，日志却自己又开起来。所以走
     * log_reconfig 把 conf 与 LogContext 一起归零，状态才真正一致。
     */
    if (wgs->logctx && log_get_logtype(wgs->logctx) > 0) {
        conf_set_int(wgs->conf, CONF_logtype, LGTYP_NONE);
        log_reconfig(wgs->logctx, wgs->conf);
    }
    cn_sync_session_menus(wgs);
    cn_sync_log_menu(wgs);
}

/*
 * Some machinery to deal with switching the window type between ANSI
 * and Unicode. We prefer Unicode, but some PuTTY builds still try to
 * run on machines so old that they don't support that mode. So we're
 * prepared to fall back to an ANSI window if we have to. For this
 * purpose, we swap out a few Windows API functions, and wrap
 * SetWindowText so that if we're not in Unicode mode we first convert
 * the wide string we're given.
 */
static bool unicode_window;
static BOOL (WINAPI *sw_PeekMessage)(LPMSG, HWND, UINT, UINT, UINT);
static LRESULT (WINAPI *sw_DispatchMessage)(const MSG *);
static LRESULT (WINAPI *sw_DefWindowProc)(HWND, UINT, WPARAM, LPARAM);
static void sw_SetWindowText(HWND hwnd, wchar_t *text)
{
    if (unicode_window) {
        SetWindowTextW(hwnd, text);
    } else {
        char *mb = dup_wc_to_mb(CP_UTF8, text, "?");
        SetWindowTextA(hwnd, mb);
        sfree(mb);
    }
}

static HINSTANCE hprev;

/*
 * Also, registering window classes has to be done in a fiddly way.
 */
#define SETUP_WNDCLASS(wndclass, classname) do {                        \
        wndclass.style = 0;                                             \
        wndclass.lpfnWndProc = WndProc;                                 \
        wndclass.cbClsExtra = 0;                                        \
        wndclass.cbWndExtra = 0;                                        \
        wndclass.hInstance = hinst;                                     \
        wndclass.hIcon = LoadIcon(hinst, MAKEINTRESOURCE(IDI_MAINICON)); \
        wndclass.hCursor = LoadCursor(NULL, IDC_IBEAM);                 \
        wndclass.hbrBackground = NULL;                                  \
        wndclass.lpszMenuName = NULL;                                   \
        wndclass.lpszClassName = classname;                             \
    } while (0)
wchar_t *terminal_window_class_w(void)
{
    static wchar_t *classname = NULL;
    if (!classname)
        classname = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
    if (!hprev) {
        WNDCLASSW wndclassw;
        SETUP_WNDCLASS(wndclassw, classname);
        RegisterClassW(&wndclassw);
    }
    return classname;
}
char *terminal_window_class_a(void)
{
    static char *classname = NULL;
    if (!classname)
        classname = dupcat(appname, ".ansi");
    if (!hprev) {
        WNDCLASSA wndclassa;
        SETUP_WNDCLASS(wndclassa, classname);
        RegisterClassA(&wndclassa);
    }
    return classname;
}

HINSTANCE hinst;

/*
 * cn: 离线变暗覆盖层（2026-12-05 主人提出）。
 *
 * 会话断开后整个终端界面压暗一档，让「已离线」一眼可辨；点
 * 「重启会话」重新连上后恢复正常亮度。
 *
 * 做法是在终端客户区上盖一个纯黑的分层子窗口，靠整体 alpha 调暗
 * 底下的内容。不改终端的绘制逻辑，也不动配色表 —— 恢复时只要把
 * 覆盖层隐藏，终端立刻回到原样，不存在「调过的颜色忘了还原」。
 *
 * 注意：WS_EX_LAYERED 用在子窗口上需要 Windows 8 及以上；Win7 及
 * 更早会退化成不显示，也就是「不变暗」，对照明与功能均无影响。
 */
#define CN_DIM_ALPHA 90          /* 90/255 ≈ 35% 黑，整体压暗一档 */

static LRESULT CALLBACK cn_dim_proc(HWND hwnd, UINT message,
                                    WPARAM wparam, LPARAM lparam)
{
    switch (message) {
      case WM_ERASEBKGND:
        return 1;               /* 整片在 WM_PAINT 里填，避免擦底色闪 */
      case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT r;
        HDC hdc = BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &r);
        FillRect(hdc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(hwnd, &ps);
        return 0;
      }
      case WM_NCHITTEST:
        return HTTRANSPARENT;   /* 鼠标穿透，终端与滚动条照常可点 */
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void cn_dim_create(WinGuiSeat *wgs)
{
    static const wchar_t classname[] = L"PuTTYCnDim";
    HINSTANCE inst = GetModuleHandle(NULL);
    WNDCLASSW wc;

    if (!GetClassInfoW(inst, classname, &wc)) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = cn_dim_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = classname;
        RegisterClassW(&wc);
    }

    wgs->dim_hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
        classname, NULL, WS_CHILD | WS_CLIPSIBLINGS,
        0, 0, 0, 0, wgs->term_hwnd, NULL, inst, NULL);
    if (wgs->dim_hwnd)
        SetLayeredWindowAttributes(wgs->dim_hwnd, 0, CN_DIM_ALPHA,
                                   LWA_ALPHA);
}

static void cn_dim_sync_size(WinGuiSeat *wgs)
{
    RECT r;

    if (!wgs || !wgs->dimmed || !wgs->dim_hwnd || !wgs->term_hwnd)
        return;
    GetClientRect(wgs->term_hwnd, &r);
    SetWindowPos(wgs->dim_hwnd, HWND_TOP, 0, 0,
                 r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void cn_set_dim(WinGuiSeat *wgs, bool dim)
{
    if (!wgs || !wgs->term_hwnd)
        return;

    if (dim) {
        if (!wgs->dim_hwnd)
            cn_dim_create(wgs);
        if (!wgs->dim_hwnd)
            return;             /* 创建失败：静默降级为不变暗 */
        wgs->dimmed = true;
        cn_dim_sync_size(wgs);
    } else {
        wgs->dimmed = false;
        if (wgs->dim_hwnd)
            ShowWindow(wgs->dim_hwnd, SW_HIDE);
    }
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    MSG msg;
    HRESULT hr;
    int guess_width, guess_height;

    dll_hijacking_protection();
    enable_dit();

    /* cn: 崩溃取证 —— 越早装越好，后面任何一步崩都能留下现场。 */
    cn_crash_trace_init();

    hinst = inst;
    hprev = prev;

    sk_init();

    /*
     * 上次若在拖动中被强杀，系统「拖动时显示窗口内容」可能被我们留在
     * 打开状态。这里先把它收拾干净，再继续启动。
     */
    restore_drag_full_on_startup();

    init_common_controls();

    /* Set Explicit App User Model Id so that jump lists don't cause
       PuTTY to hang on to removable media. */

    set_explicit_app_user_model_id();

    /* Ensure a Maximize setting in Explorer doesn't maximise the
     * config box. */
    defuse_showwindow();

    init_winver();

    /*
     * If we're running a version of Windows that doesn't support
     * WM_MOUSEWHEEL, find out what message number we should be
     * using instead.
     */
    if (osMajorVersion < 4 ||
        (osMajorVersion == 4 && osPlatformId != VER_PLATFORM_WIN32_NT))
        wm_mousewheel = RegisterWindowMessage("MSWHEEL_ROLLMSG");

    init_help();

    init_winfuncs();

    setup_gui_timing();

    WinGuiSeat *wgs = snew(WinGuiSeat);
    memset(wgs, 0, sizeof(*wgs));
    wgs_link(wgs);

    wgs->seat.vt = &win_seat_vt;
    wgs->logpolicy.vt = &win_gui_logpolicy_vt;
    wgs->termwin.vt = &windows_termwin_vt;

    wgs->caret_x = wgs->caret_y = -1;
    wgs->busy_status = BUSY_NOT;

    wgs->conf = conf_new();

    /*
     * Initialize COM.
     */
    hr = CoInitialize(NULL);
    if (hr != S_OK && hr != S_FALSE) {
        char *str = dupprintf("%s 致命错误", appname);
        cn_message_box(NULL, "初始化 COM 子系统失败",
                   str, MB_OK | MB_ICONEXCLAMATION);
        sfree(str);
        return 1;
    }

    /*
     * cn: 启动时按保存会话重建「最近会话」跳转列表（2026-12-07）。
     * 条目名称取自会话配置（串口 / 主机:端口），配置变了旧标题会
     * 过时，这里重建一次即可跟上。必须在 CoInitialize 之后，跳转
     * 列表的 COM 对象才创建得出来。
     */
    refresh_jumplist();

    /*
     * Process the command line.
     * (If the command line doesn't provide enough info to start a
     * session, this will detour via the config box.)
     */
    gui_term_process_cmdline(wgs->conf, cmdline);

    memset(&wgs->ucsdata, 0, sizeof(wgs->ucsdata));

    conf_cache_data(wgs);

    /*
     * Guess some defaults for the window size. This all gets
     * updated later, so we don't really care too much. However, we
     * do want the font width/height guesses to correspond to a
     * large font rather than a small one...
     */

    wgs->font_width = 10;
    wgs->font_height = 20;
    wgs->extra_width = 25;
    wgs->extra_height = 28;
    guess_width = wgs->extra_width + wgs->font_width * conf_get_int(
        wgs->conf, CONF_width);
    guess_height = wgs->extra_height + wgs->font_height * conf_get_int(
        wgs->conf, CONF_height);
    {
        RECT r;
        get_fullscreen_rect(wgs, &r);
        if (guess_width > r.right - r.left)
            guess_width = r.right - r.left;
        if (guess_height > r.bottom - r.top)
            guess_height = r.bottom - r.top;
    }

    {
        int winmode = WS_OVERLAPPEDWINDOW | WS_VSCROLL;
        int exwinmode = 0;
        const struct BackendVtable *vt =
            backend_vt_from_proto(be_default_protocol);
        bool resize_forbidden = false;
        if (vt && vt->flags & BACKEND_RESIZE_FORBIDDEN)
            resize_forbidden = true;
        wchar_t *uappname = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        wgs->window_name = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        wgs->icon_name = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        if (!conf_get_bool(wgs->conf, CONF_scrollbar))
            winmode &= ~(WS_VSCROLL);
        if (conf_get_int(wgs->conf, CONF_resize_action) == RESIZE_DISABLED ||
            resize_forbidden)
            winmode &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
        if (conf_get_bool(wgs->conf, CONF_alwaysontop))
            exwinmode |= WS_EX_TOPMOST;
        if (conf_get_bool(wgs->conf, CONF_sunken_edge))
            exwinmode |= WS_EX_CLIENTEDGE;

#ifdef TEST_ANSI_WINDOW
        /* For developer testing of ANSI window support, pretend
         * CreateWindowExW failed */
        wgs->term_hwnd = NULL;
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
#else
        unicode_window = true;
        sw_PeekMessage = PeekMessageW;
        sw_DispatchMessage = DispatchMessageW;
        sw_DefWindowProc = DefWindowProcW;
        wgs->term_hwnd = CreateWindowExW(
            exwinmode, terminal_window_class_w(), uappname,
            winmode, 0, 0,
            guess_width, guess_height, NULL, NULL, inst, NULL);
#endif

#if defined LEGACY_WINDOWS || defined TEST_ANSI_WINDOW
        if (!wgs->term_hwnd && GetLastError() == ERROR_CALL_NOT_IMPLEMENTED) {
            /* Fall back to an ANSI window, swapping in all the ANSI
             * window message handling functions */
            unicode_window = false;
            sw_PeekMessage = PeekMessageA;
            sw_DispatchMessage = DispatchMessageA;
            sw_DefWindowProc = DefWindowProcA;
            wgs->term_hwnd = CreateWindowExA(
                exwinmode, terminal_window_class_a(), appname,
                winmode, 0, 0,
                guess_width, guess_height, NULL, NULL, inst, NULL);
        }
#endif

        if (!wgs->term_hwnd) {
            modalfatalbox("无法创建终端窗口: %s",
                          win_strerror(GetLastError()));
        }
        memset(&wgs->dpi_info, 0, sizeof(struct _dpi_info));
        init_dpi_info(wgs);
        sfree(uappname);
    }

    SetWindowLongPtr(wgs->term_hwnd, GWLP_USERDATA, (LONG_PTR)wgs);

    /*
     * Initialise the fonts, simultaneously correcting the guesses
     * for font_{width,height}.
     */
    init_fonts(wgs, 0, 0);

    /*
     * Prepare a logical palette.
     */
    init_palette(wgs);

    /*
     * Initialise the terminal. (We have to do this _after_
     * creating the window, since the terminal is the first thing
     * which will call schedule_timer(), which will in turn call
     * timer_change_notify() which will expect hwnd to exist.)
     */
    wgs->term = term_init(wgs->conf, &wgs->ucsdata, &wgs->termwin);
    setup_clipboards(wgs->term, wgs->conf);
    wgs->logctx = log_init(&wgs->logpolicy, wgs->conf);
    term_provide_logctx(wgs->term, wgs->logctx);
    term_size(wgs->term, conf_get_int(wgs->conf, CONF_height),
              conf_get_int(wgs->conf, CONF_width),
              conf_get_int(wgs->conf, CONF_savelines));

    /*
     * Remember the size the session was configured with. WM_SIZE
     * overwrites these conf values during startup (see
     * wm_size_resize_term), and the self-check below needs the values
     * the user actually asked for.
     */
    int want_rows = conf_get_int(wgs->conf, CONF_height);
    int want_cols = conf_get_int(wgs->conf, CONF_width);

    /*
     * Correct the guesses for extra_{width,height}.
     */
    {
        RECT cr, wr;
        GetWindowRect(wgs->term_hwnd, &wr);
        GetClientRect(wgs->term_hwnd, &cr);
        wgs->offset_width = wgs->offset_height =
            conf_get_int(wgs->conf, CONF_window_border);
        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top +wgs->offset_height*2;
    }

    /*
     * Compute what size we _really_ want the window to be.
     */
    guess_width = wgs->extra_width + wgs->font_width * wgs->term->cols;
    guess_height = wgs->extra_height + wgs->font_height * wgs->term->rows;

    /*
     * Resize the window to that size, also repositioning it if it's extended
     * off the edge of a monitor.
     */
    {
        /* Find the previous coordinates of the window */
        RECT winr;
        GetWindowRect(wgs->term_hwnd, &winr);

        int x = winr.left;
        int y = winr.top;

        /* Adjust them if necessary */
        RECT war;
        if (get_workingarea_rect(wgs, &war)) {
            /*
             * Try to ensure the window is entirely within the monitor's
             * working area, by adjusting its position if not.
             *
             * We first move it left, if it overlaps off the right side. Then
             * we move it right if it overlaps off the left side. This means
             * that if it's wider than the working area (so that some overlap
             * is unavoidable), we prefer to get its left edge in bounds than
             * its right edge. Similarly, we do the y checks in the same
             * order, privileging the top edge over the bottom.
             */
            if (x + guess_width > war.right)
                x = war.right - guess_width;
            if (x < war.left)
                x = war.left;
            if (y + guess_height > war.bottom)
                y = war.bottom - guess_height;
            if (y < war.top)
                y = war.top;
        }

        /* And set the window to the final size and position we've chosen */
        SetWindowPos(wgs->term_hwnd, NULL, x, y, guess_width, guess_height,
                    SWP_NOREDRAW | SWP_NOZORDER);
    }

    /*
     * Set up a caret bitmap, with no content.
     */
    {
        char *bits;
        int size = (wgs->font_width + 15) / 16 * 2 * wgs->font_height;
        bits = snewn(size, char);
        memset(bits, 0, size);
        wgs->caretbm = CreateBitmap(wgs->font_width, wgs->font_height,
                                    1, 1, bits);
        sfree(bits);
    }
    CreateCaret(wgs->term_hwnd, wgs->caretbm,
                wgs->font_width, wgs->font_height);

    /*
     * Initialise the scroll bar.
     */
    {
        SCROLLINFO si;

        si.cbSize = sizeof(si);
        si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
        si.nMin = 0;
        si.nMax = wgs->term->rows - 1;
        si.nPage = wgs->term->rows;
        si.nPos = 0;
        SetScrollInfo(wgs->term_hwnd, SB_VERT, &si, false);
    }

    /*
     * Prepare the mouse handler.
     */
    wgs->lastact = MA_NOTHING;
    wgs->lastbtn = MBT_NOTHING;
    wgs->dbltime = GetDoubleClickTime();

    /*
     * Set up the session-control options on the system menu.
     */
    {
        HMENU m;
        int j;

        wgs->popup_menus[SYSMENU].menu = GetSystemMenu(wgs->term_hwnd, false);
        wgs->popup_menus[CTXMENU].menu = CreatePopupMenu();

        for (j = 0; j < lenof(wgs->popup_menus); j++) {
            m = wgs->popup_menus[j].menu;
            cn_append_menu(m, MF_ENABLED, IDM_COPY, "复制(&C)");
            cn_append_menu(m, MF_ENABLED, IDM_PASTE, "粘贴(&P)");
        }

        wgs->savedsess_menu = CreateMenu();
        get_sesslist(&sesslist, true);
        update_savedsess_menu(wgs);

        /*
         * Menu bar with the two custom top-level entries. Items that
         * used to live in the context menu are grouped under these.
         */
        wgs->menubar = CreateMenu();
        wgs->menu_session = CreatePopupMenu();
        wgs->menu_func = CreatePopupMenu();
        wgs->menu_log = CreatePopupMenu();

        cn_append_menu(wgs->menu_session, MF_ENABLED, IDM_NEWSESS,
                   "新会话(&W)...");
        cn_append_menu(wgs->menu_session, MF_ENABLED, IDM_RECONF,
                   "会话设置(&G)...");
        /*
         * cn: 「重启会话」（2026-11-09 主人要求）。语义与右键菜单里
         * 那一项完全一致：只在离线（backend 已销毁）时可点，点了就
         * 重新 start_backend。在线时置灰 —— 此时重启没有意义，真要
         * 断开请用「会话设置」或直接关窗。
         *
         * 注意这一项与右键菜单里的 IDM_RESTART 共用同一个 ID，两处
         * 的启用状态必须同步维护（见 cn_sync_session_menus）。
         */
        cn_append_menu(wgs->menu_session,
                   wgs->backend ? MF_GRAYED : MF_ENABLED,
                   IDM_RESTART, "重启会话(&R)");
        /*
         * cn: 文件传输入口。只有 SSH 会话才有意义，其他协议置灰。
         * 另外一定要在连接建立之后才可用，否则拿不到可用的 conf
         * 和已认证的会话参数。
         */
        cn_append_menu(wgs->menu_session, MF_SEPARATOR, 0, 0);
        {
            bool can_xfer = (wgs->backend != NULL) &&
                conf_get_int(wgs->conf, CONF_protocol) == PROT_SSH;
            cn_append_menu(wgs->menu_session,
                       can_xfer ? MF_ENABLED : MF_GRAYED,
                       IDM_XFER, "文件传输(&F)...");
        }
        /*
         * cn: 「日志」顶级菜单（2026-11-09 主人要求，与「会话」平级）。
         *
         * 两个入口互补，按当前日志状态互斥置灰：
         *   开始记录日志 —— 当前没在记才可点；
         *   停止记录日志 —— 当前正在记才可点。
         * 状态判定看 LogContext 里的 logtype（>0 表示在记），不看
         * conf —— conf 里可能是用户配置的旧值，与运行态未必一致。
         */
        cn_append_menu(wgs->menu_log, MF_ENABLED, IDM_LOGSTART,
                   "开始记录日志(&S)");
        cn_append_menu(wgs->menu_log, MF_ENABLED, IDM_LOGSTOP,
                   "停止记录日志(&T)");
        cn_sync_log_menu(wgs);
        cn_sync_session_menus(wgs);

        cn_append_menu(wgs->menu_func, MF_ENABLED, IDM_SHOWLOG,
                   "事件日志(&E)");
        cn_append_menu(wgs->menu_func, MF_ENABLED, IDM_COPYALL,
                   "全部复制到剪贴板(&O)");
        cn_append_menu(wgs->menu_func, MF_ENABLED, IDM_RESET, "清屏(&T)");
        cn_append_menu(wgs->menu_func, MF_ENABLED, IDM_CLRSB,
                   "清空回滚内容(&L)");

        cn_append_menu(wgs->menubar, MF_POPUP | MF_ENABLED,
                   (UINT_PTR)wgs->menu_session, "会话(&S)");
        cn_append_menu(wgs->menubar, MF_POPUP | MF_ENABLED,
                   (UINT_PTR)wgs->menu_log, "日志(&L)");
        cn_append_menu(wgs->menubar, MF_POPUP | MF_ENABLED,
                   (UINT_PTR)wgs->menu_func, "功能(&F)");
        SetMenu(wgs->term_hwnd, wgs->menubar);

        for (j = 0; j < lenof(wgs->popup_menus); j++) {
            m = wgs->popup_menus[j].menu;

            cn_append_menu(m, MF_SEPARATOR, 0, 0);
            cn_append_menu(m, MF_ENABLED, IDM_CLRSB, "清空回滚内容(&L)");
            cn_append_menu(m, MF_SEPARATOR, 0, 0);
            cn_append_menu(m, (conf_get_int(wgs->conf, CONF_resize_action)
                           == RESIZE_DISABLED) ? MF_GRAYED : MF_ENABLED,
                       IDM_FULLSCREEN, "全屏(&F)");
            cn_append_menu(m, MF_SEPARATOR, 0, 0);
            if (has_help())
                cn_append_menu(m, MF_ENABLED, IDM_HELP, "帮助(&H)");
            /* 关于/帮助按钮已按改造移除，菜单里不再保留「关于」项。 */
        }

        /*
         * cn: 所有菜单项建齐后按当前键位把括号提示换成 F1/F2 等。
         * 必须在上面的 cn_sync_log_menu/cn_sync_session_menus 之后，
         * 免得置灰状态被顺手改掉（这里只动 MIIM_STRING）。
         */
        cn_sync_fkey_menu_labels(wgs);
    }

    /*
     * The window was measured and sized above while it still had no menu
     * bar, so the non-client height was short by the menu's height and
     * the window came out a row or two smaller than the session asked
     * for. Now that the frame is complete, measure it again, restore the
     * configured terminal size and resize the window to fit. Doing this
     * before ShowWindow means the correction is never visible.
     */
    {
        RECT cr, wr;
        POINT client_origin;
        int left_border;

        /*
         * The menu bar was attached only a moment ago, so the window's
         * non-client area still describes the old menu-less frame until
         * the next WM_NCCALCSIZE. Resize once to force that recalculation
         * before measuring, otherwise the measurement is wrong (and
         * AdjustWindowRectEx is no help either: it models the style bits
         * rather than PuTTY's scroll bar, so it gets both dimensions off).
         */
        SetWindowPos(wgs->term_hwnd, NULL, 0, 0,
                     wgs->font_width * want_cols + 60,
                     wgs->font_height * want_rows + 80,
                     SWP_NOZORDER);

        GetWindowRect(wgs->term_hwnd, &wr);
        GetClientRect(wgs->term_hwnd, &cr);
        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top + wgs->offset_height*2;
        if (wgs->term->rows != want_rows || wgs->term->cols != want_cols)
            term_size(wgs->term, want_rows, want_cols,
                      conf_get_int(wgs->conf, CONF_savelines));

        /*
         * The left border of the frame is non-client area, so a window
         * sitting at x=0 still puts its text a few pixels in and leaves a
         * visible strip of frame at the screen edge. Shift the window left
         * by exactly that border so the client area - the terminal itself -
         * starts at x=0. Only the horizontal position moves: the title bar
         * stays on screen, so the window can still be dragged and closed.
         */
        client_origin.x = 0;
        client_origin.y = 0;
        ClientToScreen(wgs->term_hwnd, &client_origin);
        left_border = client_origin.x - wr.left;

        SetWindowPos(wgs->term_hwnd, NULL, -left_border, 0,
                     wgs->extra_width + wgs->font_width*wgs->term->cols,
                     wgs->extra_height + wgs->font_height*wgs->term->rows,
                     SWP_NOZORDER);
        conf_set_int(wgs->conf, CONF_height, want_rows);
        conf_set_int(wgs->conf, CONF_width, want_cols);
    }

    if (restricted_acl()) {
        lp_eventlog(&wgs->logpolicy, "使用受限进程 ACL 运行");
    }

    winselgui_set_hwnd(wgs->term_hwnd);
    start_backend(wgs);

    /*
     * Set up the initial input locale.
     */
    set_input_locale(wgs, GetKeyboardLayout(0));

    /*
     * Finally show the window!
     */
    ShowWindow(wgs->term_hwnd, show);
    SetForegroundWindow(wgs->term_hwnd);

    term_set_focus(wgs->term, GetForegroundWindow() == wgs->term_hwnd);
    UpdateWindow(wgs->term_hwnd);

    gui_terminal_ready(wgs->term_hwnd, &wgs->seat, wgs->backend);

    while (1) {
        int n;
        DWORD timeout;

        if (toplevel_callback_pending() ||
            PeekMessage(&msg, NULL, 0, 0, PM_NOREMOVE)) {
            /*
             * If we have anything we'd like to do immediately, set
             * the timeout for MsgWaitForMultipleObjects to zero so
             * that we'll only do a quick check of our handles and
             * then get on with whatever that was.
             *
             * One such option is a pending toplevel callback. The
             * other is a non-empty Windows message queue, which you'd
             * think we could leave to MsgWaitForMultipleObjects to
             * check for us along with all the handles, but in fact we
             * can't because once PeekMessage in one iteration of this
             * loop has removed a message from the queue, the whole
             * queue is considered uninteresting by the next
             * invocation of MWFMO. So we check ourselves whether the
             * message queue is non-empty, and if so, set this timeout
             * to zero to ensure MWFMO doesn't block.
             */
            timeout = 0;
        } else {
            timeout = INFINITE;
            /* The messages seem unreliable; especially if we're being tricky */
            term_set_focus(wgs->term, GetForegroundWindow() == wgs->term_hwnd);
        }

        HandleWaitList *hwl = get_handle_wait_list();

        n = MsgWaitForMultipleObjects(hwl->nhandles, hwl->handles, false,
                                      timeout, QS_ALLINPUT);

        if ((unsigned)(n - WAIT_OBJECT_0) < (unsigned)hwl->nhandles)
            handle_wait_activate(hwl, n - WAIT_OBJECT_0);
        handle_wait_list_free(hwl);

        while (sw_PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                goto finished;         /* two-level break */

            HWND logbox = event_log_window();
            if (!(IsWindow(logbox) && IsDialogMessage(logbox, &msg)))
                sw_DispatchMessage(&msg);

            /*
             * WM_NETEVENT messages seem to jump ahead of others in
             * the message queue. I'm not sure why; the docs for
             * PeekMessage mention that messages are prioritised in
             * some way, but I'm unclear on which priorities go where.
             *
             * Anyway, in practice I observe that WM_NETEVENT seems to
             * jump to the head of the queue, which means that if we
             * were to only process one message every time round this
             * loop, we'd get nothing but NETEVENTs if the server
             * flooded us with data, and stop responding to any other
             * kind of window message. So instead, we keep on round
             * this loop until we've consumed at least one message
             * that _isn't_ a NETEVENT, or run out of messages
             * completely (whichever comes first). And we don't go to
             * run_toplevel_callbacks (which is where the netevents
             * are actually processed, causing fresh NETEVENT messages
             * to appear) until we've done this.
             */
            if (msg.message != WM_NETEVENT)
                break;
        }

        run_toplevel_callbacks();
    }

  finished:
    cleanup_exit(msg.wParam);          /* this doesn't return... */
    return msg.wParam;                 /* ... but optimiser doesn't know */
}

static void wgs_cleanup(WinGuiSeat *wgs)
{
    deinit_fonts(wgs);
    sfree(wgs->logpal);
    if (wgs->pal)
        DeleteObject(wgs->pal);
    wgs_unlink(wgs);
    sfree(wgs);
}

char *handle_restrict_acl_cmdline_prefix(char *p)
{
    /*
     * Process the &R prefix on a command line, which is equivalent to
     * -restrict-acl but lexically easier to prepend when another
     * instance of ourself automatically constructs a command line.
     *
     * If successful, restricts the process ACL and advances the input
     * pointer past the prefix. Returns the updated pointer (whether
     * it moved or not).
     */
    while (*p && isspace((unsigned char)*p))
        p++;
    if (*p == '&' && p[1] == 'R' &&
        (!p[2] || p[2] == '@' || p[2] == '&')) {
        /* &R restrict-acl prefix */
        restrict_process_acl();
        p += 2;
    }
    return p;
}

bool handle_special_sessionname_cmdline(char *p, Conf *conf)
{
    /*
     * Process the special form of command line with an initial @
     * followed by the name of a saved session with _no quoting or
     * escaping_. This is a very convenient means of automated
     * saved-session launching, via IDM_SAVEDSESS or Windows 7 jump
     * lists.
     *
     * If successful, the whole command line has been interpreted in
     * this way, so there's nothing left to parse into other arguments.
     */
    if (*p != '@')
        return false;

    ptrlen sessionname = ptrlen_from_asciz(p + 1);
    while (sessionname.len > 0 &&
           isspace(((unsigned char *)sessionname.ptr)[sessionname.len-1]))
        sessionname.len--;

    char *dup = mkstr(sessionname);
    bool loaded = do_defaults(dup, conf);
    sfree(dup);

    return loaded;
}

bool handle_special_filemapping_cmdline(char *p, Conf *conf)
{
    /*
     * Process the special form of command line with an initial &
     * followed by the hex value of a HANDLE for a file mapping object
     * and the size of the data contained in it, which we must
     * interpret as a serialised Conf.
     *
     * If successful, the whole command line has been interpreted in
     * this way, so there's nothing left to parse into other arguments.
     */

    if (*p != '&')
        return false;

    HANDLE filemap;
    unsigned cpsize;
    if (sscanf(p + 1, "%p:%u", &filemap, &cpsize) != 2)
        return false;

    void *cp = MapViewOfFile(filemap, FILE_MAP_READ, 0, 0, cpsize);
    if (!cp)
        return false;

    BinarySource src[1];
    BinarySource_BARE_INIT(src, cp, cpsize);
    if (!conf_deserialise(conf, src))
        modalfatalbox("序列化配置数据无效");
    UnmapViewOfFile(cp);
    CloseHandle(filemap);
    return true;
}

static void setup_clipboards(Terminal *term, Conf *conf)
{
    assert(term->mouse_select_clipboards[0] == CLIP_LOCAL);

    term->n_mouse_select_clipboards = 1;

    if (conf_get_bool(conf, CONF_mouseautocopy)) {
        term->mouse_select_clipboards[
            term->n_mouse_select_clipboards++] = CLIP_SYSTEM;
    }

    switch (conf_get_int(conf, CONF_mousepaste)) {
      case CLIPUI_IMPLICIT:
        term->mouse_paste_clipboard = CLIP_LOCAL;
        break;
      case CLIPUI_EXPLICIT:
        term->mouse_paste_clipboard = CLIP_SYSTEM;
        break;
      default:
        term->mouse_paste_clipboard = CLIP_NULL;
        break;
    }
}

/*
 * Clean up and exit.
 */
void cleanup_exit(int code)
{
    /*
     * Clean up.
     */
    while (wgslisthead.next != &wgslisthead) {
        WinGuiSeat *wgs = container_of(
            wgslisthead.next, WinGuiSeat, wgslistnode);
        wgs_cleanup(wgs);
    }
    sk_cleanup();

    random_save_seed();
    shutdown_help();

    /* Clean up COM. */
    CoUninitialize();

    exit(code);
}

/*
 * Refresh the saved-session submenu from `sesslist'.
 */
static void update_savedsess_menu(WinGuiSeat *wgs)
{
    int i;
    while (DeleteMenu(wgs->savedsess_menu, 0, MF_BYPOSITION)) ;
    /* skip sesslist.sessions[0] == Default Settings */
    for (i = 1;
         i < ((sesslist.nsessions <= MENU_SAVED_MAX+1) ? sesslist.nsessions
                                                       : MENU_SAVED_MAX+1);
         i++)
        cn_append_menu(wgs->savedsess_menu, MF_ENABLED,
                   IDM_SAVED_MIN + (i-1)*MENU_SAVED_STEP,
                   sesslist.sessions[i]);
    if (sesslist.nsessions <= 1)
        cn_append_menu(wgs->savedsess_menu, MF_GRAYED, IDM_SAVED_MIN,
                   "(没有会话)");
}

/*
 * Update the Special Commands submenu.
 */
static void win_seat_update_specials_menu(Seat *seat)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    HMENU new_menu;
    int i;

    if (wgs->backend)
        wgs->specials = backend_get_specials(wgs->backend);
    else
        wgs->specials = NULL;

    if (wgs->specials) {
        /* We can't use Windows to provide a stack for submenus, so
         * here's a lame "stack" that will do for now. */
        HMENU saved_menu = NULL;
        int nesting = 1;
        new_menu = CreatePopupMenu();
        for (i = 0; nesting > 0; i++) {
            assert(IDM_SPECIAL_MIN + 0x10 * i < IDM_SPECIAL_MAX);
            switch (wgs->specials[i].code) {
              case SS_SEP:
                cn_append_menu(new_menu, MF_SEPARATOR, 0, 0);
                break;
              case SS_SUBMENU:
                assert(nesting < 2);
                nesting++;
                saved_menu = new_menu; /* XXX lame stacking */
                new_menu = CreatePopupMenu();
                cn_append_menu(saved_menu, MF_POPUP | MF_ENABLED,
                           (UINT_PTR) new_menu, wgs->specials[i].name);
                break;
              case SS_EXITMENU:
                nesting--;
                if (nesting) {
                    new_menu = saved_menu; /* XXX lame stacking */
                    saved_menu = NULL;
                }
                break;
              default:
                cn_append_menu(new_menu, MF_ENABLED, IDM_SPECIAL_MIN + 0x10 * i,
                           wgs->specials[i].name);
                break;
            }
        }
        /* Squirrel the highest special. */
        wgs->n_specials = i - 1;
    } else {
        new_menu = NULL;
        wgs->n_specials = 0;
    }

    /*
     * The Special Commands submenu lives in the menu bar's "功能"
     * entry, ahead of the event log.
     */
    if (wgs->menu_func) {
        if (wgs->specials_menu) {
            /* XXX does this free up all submenus? */
            DeleteMenu(wgs->menu_func, (UINT_PTR)wgs->specials_menu,
                       MF_BYCOMMAND);
            DeleteMenu(wgs->menu_func, IDM_SPECIALSEP, MF_BYCOMMAND);
        }
        if (new_menu) {
            cn_insert_menu(wgs->menu_func, IDM_SHOWLOG,
                       MF_BYCOMMAND | MF_POPUP | MF_ENABLED,
                       (UINT_PTR) new_menu, "特殊命令(&P)");
            cn_insert_menu(wgs->menu_func, IDM_SHOWLOG,
                       MF_BYCOMMAND | MF_SEPARATOR, IDM_SPECIALSEP, 0);
        }
    }
    wgs->specials_menu = new_menu;
}

static void update_mouse_pointer(WinGuiSeat *wgs)
{
    LPTSTR curstype = NULL;
    bool force_visible = false;
    static bool forced_visible = false;
    switch (wgs->busy_status) {
      case BUSY_NOT:
        if (wgs->pointer_indicates_raw_mouse)
            curstype = IDC_ARROW;
        else
            curstype = IDC_IBEAM;
        break;
      case BUSY_WAITING:
        curstype = IDC_APPSTARTING; /* this may be an abuse */
        force_visible = true;
        break;
      case BUSY_CPU:
        curstype = IDC_WAIT;
        force_visible = true;
        break;
      default:
        unreachable("Bad busy_status");
    }
    {
        HCURSOR cursor = LoadCursor(NULL, curstype);
        SetClassLongPtr(wgs->term_hwnd, GCLP_HCURSOR, (LONG_PTR)cursor);
        SetCursor(cursor); /* force redraw of cursor at current posn */
    }
    if (force_visible != forced_visible) {
        /* We want some cursor shapes to be visible always.
         * Along with show_mouseptr(), this manages the ShowCursor()
         * counter such that if we switch back to a non-force_visible
         * cursor, the previous visibility state is restored. */
        ShowCursor(force_visible);
        forced_visible = force_visible;
    }
}

static void win_seat_set_busy_status(Seat *seat, BusyStatus status)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    wgs->busy_status = status;
    update_mouse_pointer(wgs);
}

static void wintw_set_raw_mouse_mode(TermWin *tw, bool activate)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    wgs->send_raw_mouse = activate;
}

static void wintw_set_raw_mouse_mode_pointer(TermWin *tw, bool activate)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    wgs->pointer_indicates_raw_mouse = activate;
    update_mouse_pointer(wgs);
}

/*
 * cn: 把内部 UTF-8 文本转成终端当前行编码。
 *
 * 终端是按 line_codepage 解释送进去的字节的：UTF-8 会话（现代 Linux
 * 默认）直接原样写；GBK 等老会话若写 UTF-8 就会显示成乱码。line_codepage
 * 尚未确定（0）时按 UTF-8 处理。
 */
static char *cn_term_encode(WinGuiSeat *wgs, const char *utf8)
{
    int cp = wgs->ucsdata.line_codepage;
    wchar_t *w;
    char *ret;

    if (cp <= 0 || cp == CP_UTF8)
        return dupstr(utf8);
    w = dup_mb_to_wc(CP_UTF8, utf8);
    ret = dup_wc_to_mb(cp, w, "?");
    sfree(w);
    return ret;
}

/*
 * cn: 把后端错误文本整理成终端里的多行提示。
 *
 * 后端的致命错误自带换行（SSH 断开消息现在是「说明」+「服务器原话」
 * 两段）。终端里裸 \n 只下移不回列，直接用会顶在上一行结尾的列上，
 * 缩进错乱。这里把所有换行统一成 \r\n，并去掉每行首尾空白与空行，
 * 让每一段都从第 0 列干净地另起一行。
 */
static char *cn_break_lines(const char *text)
{
    size_t cap = strlen(text) * 3 + 1;
    char *ret = snewn(cap, char), *d = ret;
    const char *s = text;

    while (*s) {
        const char *eol = s, *end;

        while (*eol && *eol != '\r' && *eol != '\n')
            eol++;
        end = eol;
        while (end > s && (end[-1] == ' ' || end[-1] == '\t'))
            end--;
        while (s < end && (*s == ' ' || *s == '\t'))
            s++;
        if (end > s) {
            if (d != ret) {
                *d++ = '\r';
                *d++ = '\n';
            }
            memcpy(d, s, end - s);
            d += end - s;
        }
        s = eol;
        while (*s == '\r' || *s == '\n')
            s++;
    }
    *d = '\0';
    return ret;
}

/*
 * Print a message box and close the connection.
 */
static void win_seat_connection_fatal(Seat *seat, const char *msg)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    char *title = dupprintf("%s 致命错误", appname);
    /*
     * cn: 弹模态错误框之前先把标题切到「已离线」——MessageBox 会把
     * 后面的 close_session 一直堵到用户点确认，不先切的话弹框期间
     * 标题还停在「正在连接...」。
     */
    cn_set_offline_title(wgs);

    /*
     * cn: 终端里再留一行红字（2026-12-05 主人要求，仿 MobaXterm）。
     * 原版断开只弹一个框，框关掉后终端静悄悄，看不出什么时候断的、
     * 为什么断。这里先复位颜色再写亮红，末尾恢复默认，免得后续输出
     * 全被染红。
     *
     * 必须在弹框之前写完并强制重绘：MessageBox 是模态的，会堵住
     * 消息循环，等用户点确定才画的话弹框期间终端还是旧画面。
     */
    {
        char *body = cn_break_lines(msg ? msg : "");
        char *raw = dupprintf(
            "\r\n\033[0m\033[1;31m*** 连接已断开：%s\033[0m\r\n", body);
        sfree(body);
        char *line = cn_term_encode(wgs, raw);
        sfree(raw);
        term_data(wgs->term, line, strlen(line));
        sfree(line);
        term_update(wgs->term);
    }

    show_mouseptr(wgs, true);
    cn_message_box(wgs->term_hwnd, msg, title, MB_ICONERROR | MB_OK);
    sfree(title);

    if (conf_get_int(wgs->conf, CONF_close_on_exit) == FORCE_ON)
        PostQuitMessage(1);
    else {
        queue_toplevel_callback(close_session, wgs);
    }
}

/*
 * Print a message box and don't close the connection.
 */
static void win_seat_nonfatal(Seat *seat, const char *msg)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    char *title = dupprintf("%s 错误", appname);
    show_mouseptr(wgs, true);
    cn_message_box(wgs->term_hwnd, msg, title, MB_ICONERROR | MB_OK);
    sfree(title);
}

static HWND find_window_for_msgbox(void)
{
    if (wgslisthead.next != &wgslisthead) {
        WinGuiSeat *wgs = container_of(
            wgslisthead.next, WinGuiSeat, wgslistnode);
        return wgs->term_hwnd;
    }
    return NULL;
}

/*
 * Report an error at the command-line parsing stage.
 */
void cmdline_error(const char *fmt, ...)
{
    va_list ap;
    char *message, *title;

    va_start(ap, fmt);
    message = dupvprintf(fmt, ap);
    va_end(ap);
    title = dupprintf("%s 命令行错误", appname);
    cn_message_box(find_window_for_msgbox(), message, title, MB_ICONERROR | MB_OK);
    sfree(message);
    sfree(title);
    exit(1);
}

static inline rgb rgb_from_colorref(COLORREF cr)
{
    rgb toret;
    toret.r = GetRValue(cr);
    toret.g = GetGValue(cr);
    toret.b = GetBValue(cr);
    return toret;
}

static void wintw_palette_get_overrides(TermWin *tw, Terminal *term)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (conf_get_bool(wgs->conf, CONF_system_colour)) {
        rgb rgb;

        rgb = rgb_from_colorref(GetSysColor(COLOR_WINDOWTEXT));
        term_palette_override(term, OSC4_COLOUR_fg, rgb);
        term_palette_override(term, OSC4_COLOUR_fg_bold, rgb);

        rgb = rgb_from_colorref(GetSysColor(COLOR_WINDOW));
        term_palette_override(term, OSC4_COLOUR_bg, rgb);
        term_palette_override(term, OSC4_COLOUR_bg_bold, rgb);

        rgb = rgb_from_colorref(GetSysColor(COLOR_HIGHLIGHTTEXT));
        term_palette_override(term, OSC4_COLOUR_cursor_fg, rgb);

        rgb = rgb_from_colorref(GetSysColor(COLOR_HIGHLIGHT));
        term_palette_override(term, OSC4_COLOUR_cursor_bg, rgb);
    }
}

/*
 * This is a wrapper to ExtTextOut() to force Windows to display
 * the precise glyphs we give it. Otherwise it would do its own
 * bidi and Arabic shaping, and we would end up uncertain which
 * characters it had put where.
 */
static void exact_textout(HDC hdc, int x, int y, CONST RECT *lprc,
                          unsigned short *lpString, UINT cbCount,
                          CONST INT *lpDx, bool opaque)
{
#if HAVE_GCP_RESULTSW
    GCP_RESULTSW gcpr;
#else
    /*
     * If building against old enough headers that the GCP_RESULTSW
     * type isn't available, we can make do with GCP_RESULTS proper:
     * the differences aren't important to us (the only variable-width
     * string parameter is one we don't use anyway).
     */
    GCP_RESULTS gcpr;
#endif
    char *buffer = snewn(cbCount*2+2, char);
    char *classbuffer = snewn(cbCount, char);
    memset(&gcpr, 0, sizeof(gcpr));
    memset(buffer, 0, cbCount*2+2);
    memset(classbuffer, GCPCLASS_NEUTRAL, cbCount);

    gcpr.lStructSize = sizeof(gcpr);
    gcpr.lpGlyphs = (void *)buffer;
    gcpr.lpClass = (void *)classbuffer;
    gcpr.nGlyphs = cbCount;
    GetCharacterPlacementW(hdc, lpString, cbCount, 0, &gcpr,
                           FLI_MASK | GCP_CLASSIN | GCP_DIACRITIC);

    ExtTextOut(hdc, x, y,
               ETO_GLYPH_INDEX | ETO_CLIPPED | (opaque ? ETO_OPAQUE : 0),
               lprc, buffer, cbCount, lpDx);
}

/*
 * The exact_textout() wrapper, unfortunately, destroys the useful
 * Windows `font linking' behaviour: automatic handling of Unicode
 * code points not supported in this font by falling back to a font
 * which does contain them. Therefore, we adopt a multi-layered
 * approach: for any potentially-bidi text, we use exact_textout(),
 * and for everything else we use a simple ExtTextOut as we did
 * before exact_textout() was introduced.
 */
static void general_textout(
    WinGuiSeat *wgs, HDC hdc, int x, int y, CONST RECT *lprc,
    unsigned short *lpString, UINT cbCount, CONST INT *lpDx, bool opaque)
{
    int i, j, xp, xn;
    int bkmode = 0;
    bool got_bkmode = false;

    xp = xn = x;

    for (i = 0; i < (int)cbCount ;) {
        bool rtl = is_rtl(lpString[i]);

        xn += lpDx[i];

        for (j = i+1; j < (int)cbCount; j++) {
            if (rtl != is_rtl(lpString[j]))
                break;
            xn += lpDx[j];
        }

        /*
         * Now [i,j) indicates a maximal substring of lpString
         * which should be displayed using the same textout
         * function.
         */
        if (rtl) {
            exact_textout(hdc, xp, y, lprc, lpString+i, j-i,
                          wgs->font_varpitch ? NULL : lpDx+i, opaque);
        } else {
            ExtTextOutW(hdc, xp, y, ETO_CLIPPED | (opaque ? ETO_OPAQUE : 0),
                        lprc, lpString+i, j-i,
                        wgs->font_varpitch ? NULL : lpDx+i);
        }

        i = j;
        xp = xn;

        bkmode = GetBkMode(hdc);
        got_bkmode = true;
        SetBkMode(hdc, TRANSPARENT);
        opaque = false;
    }

    if (got_bkmode)
        SetBkMode(hdc, bkmode);
}

static int get_font_width(WinGuiSeat *wgs, HDC hdc, const TEXTMETRIC *tm)
{
    int ret;
    /* Note that the TMPF_FIXED_PITCH bit is defined upside down :-( */
    if (!(tm->tmPitchAndFamily & TMPF_FIXED_PITCH)) {
        ret = tm->tmAveCharWidth;
    } else {
#define FIRST '0'
#define LAST '9'
        ABCFLOAT widths[LAST-FIRST + 1];
        int j;

        wgs->font_varpitch = true;
        wgs->font_dualwidth = true;
        if (GetCharABCWidthsFloat(hdc, FIRST, LAST, widths)) {
            ret = 0;
            for (j = 0; j < lenof(widths); j++) {
                int width = (int)(0.5 + widths[j].abcfA +
                                  widths[j].abcfB + widths[j].abcfC);
                if (ret < width)
                    ret = width;
            }
        } else {
            ret = tm->tmMaxCharWidth;
        }
#undef FIRST
#undef LAST
    }
    return ret;
}

static void init_dpi_info(WinGuiSeat *wgs)
{
    if (wgs->dpi_info.cur_dpi.x == 0 || wgs->dpi_info.cur_dpi.y == 0) {
        if (p_GetDpiForMonitor && p_MonitorFromWindow) {
            UINT dpiX, dpiY;
            HMONITOR currentMonitor = p_MonitorFromWindow(
                wgs->term_hwnd, MONITOR_DEFAULTTOPRIMARY);
            if (p_GetDpiForMonitor(currentMonitor, MDT_EFFECTIVE_DPI,
                                   &dpiX, &dpiY) == S_OK) {
                wgs->dpi_info.cur_dpi.x = (int)dpiX;
                wgs->dpi_info.cur_dpi.y = (int)dpiY;
            }
        }

        /* Fall back to system DPI */
        if (wgs->dpi_info.cur_dpi.x == 0 || wgs->dpi_info.cur_dpi.y == 0) {
            HDC hdc = GetDC(wgs->term_hwnd);
            wgs->dpi_info.cur_dpi.x = GetDeviceCaps(hdc, LOGPIXELSX);
            wgs->dpi_info.cur_dpi.y = GetDeviceCaps(hdc, LOGPIXELSY);
            ReleaseDC(wgs->term_hwnd, hdc);
        }
    }
}

/*
 * Initialise all the fonts we will need initially. There may be as many as
 * three or as few as one.  The other (potentially) twenty-one fonts are done
 * if/when they are needed.
 *
 * We also:
 *
 * - check the font width and height, correcting our guesses if
 *   necessary.
 *
 * - verify that the bold font is the same width as the ordinary
 *   one, and engage shadow bolding if not.
 *
 * - verify that the underlined font is the same width as the
 *   ordinary one (manual underlining by means of line drawing can
 *   be done in a pinch).
 *
 * - find a trust sigil icon that will look OK with the chosen font.
 */
static void init_fonts(WinGuiSeat *wgs, int pick_width, int pick_height)
{
    TEXTMETRIC tm;
    OUTLINETEXTMETRIC otm;
    CPINFO cpinfo;
    FontSpec *font;
    int fontsize[3];
    int i;
    int quality;
    HDC hdc;
    int fw_dontcare, fw_bold;

    for (i = 0; i < FONT_MAXNO; i++)
        wgs->fonts[i] = NULL;

    wgs->bold_font_mode =
        conf_get_int(wgs->conf, CONF_bold_style) & BOLD_STYLE_FONT ?
        BOLD_FONT : BOLD_NONE;
    wgs->bold_colours =
        conf_get_int(wgs->conf, CONF_bold_style) & BOLD_STYLE_COLOUR ?
        true : false;
    wgs->und_mode = UND_FONT;

    font = conf_get_fontspec(wgs->conf, CONF_font);
    if (font->isbold) {
        fw_dontcare = FW_BOLD;
        fw_bold = FW_HEAVY;
    } else {
        fw_dontcare = FW_DONTCARE;
        fw_bold = FW_BOLD;
    }

    hdc = GetDC(wgs->term_hwnd);

    if (pick_height)
        wgs->font_height = pick_height;
    else {
        wgs->font_height = font->height;
        if (wgs->font_height > 0) {
            wgs->font_height = -MulDiv(
                wgs->font_height, wgs->dpi_info.cur_dpi.y, 72);
        }
    }
    wgs->font_width = pick_width;

    quality = conf_get_int(wgs->conf, CONF_font_quality);
#define f(i,c,w,u)                                                      \
    wgs->fonts[i] = CreateFont(                                         \
        wgs->font_height, wgs->font_width, 0, 0, w, false, u, false, c, \
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, FONT_QUALITY(quality), \
        FIXED_PITCH | FF_DONTCARE, font->name)

    f(FONT_NORMAL, font->charset, fw_dontcare, false);

    SelectObject(hdc, wgs->fonts[FONT_NORMAL]);
    GetTextMetrics(hdc, &tm);
    if (GetOutlineTextMetrics(hdc, sizeof(otm), &otm))
        wgs->font_strikethrough_y = tm.tmAscent - otm.otmsStrikeoutPosition;
    else
        wgs->font_strikethrough_y = tm.tmAscent - (tm.tmAscent * 3 / 8);

    GetObject(wgs->fonts[FONT_NORMAL], sizeof(LOGFONT), &wgs->lfont);

    /* Note that the TMPF_FIXED_PITCH bit is defined upside down :-( */
    if (!(tm.tmPitchAndFamily & TMPF_FIXED_PITCH)) {
        wgs->font_varpitch = false;
        wgs->font_dualwidth = (tm.tmAveCharWidth != tm.tmMaxCharWidth);
    } else {
        wgs->font_varpitch = true;
        wgs->font_dualwidth = true;
    }
    if (pick_width == 0 || pick_height == 0) {
        wgs->font_height = tm.tmHeight;
        wgs->font_width = get_font_width(wgs, hdc, &tm);
    }

    {
        CHARSETINFO info;
        DWORD cset = tm.tmCharSet;
        memset(&info, 0xFF, sizeof(info));

        /* !!! Yes the next line is right */
        if (cset == OEM_CHARSET)
            wgs->ucsdata.font_codepage = GetOEMCP();
        else if (TranslateCharsetInfo ((DWORD *)(ULONG_PTR)cset,
                                       &info, TCI_SRCCHARSET))
            wgs->ucsdata.font_codepage = info.ciACP;
        else
            wgs->ucsdata.font_codepage = -1;

        GetCPInfo(wgs->ucsdata.font_codepage, &cpinfo);
        wgs->ucsdata.dbcs_screenfont = (cpinfo.MaxCharSize > 1);
    }

    f(FONT_UNDERLINE, font->charset, fw_dontcare, true);

    /*
     * Some fonts, e.g. 9-pt Courier, draw their underlines
     * outside their character cell. We successfully prevent
     * screen corruption by clipping the text output, but then
     * we lose the underline completely. Here we try to work
     * out whether this is such a font, and if it is, we set a
     * flag that causes underlines to be drawn by hand.
     *
     * Having tried other more sophisticated approaches (such
     * as examining the TEXTMETRIC structure or requesting the
     * height of a string), I think we'll do this the brute
     * force way: we create a small bitmap, draw an underlined
     * space on it, and test to see whether any pixels are
     * foreground-coloured. (Since we expect the underline to
     * go all the way across the character cell, we only search
     * down a single column of the bitmap, half way across.)
     */
    {
        HDC und_dc;
        HBITMAP und_bm, und_oldbm;
        int i;
        bool gotit;
        COLORREF c;

        und_dc = CreateCompatibleDC(hdc);
        und_bm = CreateCompatibleBitmap(
            hdc, wgs->font_width, wgs->font_height);
        und_oldbm = SelectObject(und_dc, und_bm);
        SelectObject(und_dc, wgs->fonts[FONT_UNDERLINE]);
        SetTextAlign(und_dc, TA_TOP | TA_LEFT | TA_NOUPDATECP);
        SetTextColor(und_dc, RGB(255, 255, 255));
        SetBkColor(und_dc, RGB(0, 0, 0));
        SetBkMode(und_dc, OPAQUE);
        ExtTextOut(und_dc, 0, 0, ETO_OPAQUE, NULL, " ", 1, NULL);
        gotit = false;
        for (i = 0; i < wgs->font_height; i++) {
            c = GetPixel(und_dc, wgs->font_width / 2, i);
            if (c != RGB(0, 0, 0))
                gotit = true;
        }
        SelectObject(und_dc, und_oldbm);
        DeleteObject(und_bm);
        DeleteDC(und_dc);
        if (!gotit) {
            wgs->und_mode = UND_LINE;
            DeleteObject(wgs->fonts[FONT_UNDERLINE]);
            wgs->fonts[FONT_UNDERLINE] = 0;
        }
    }

    if (wgs->bold_font_mode == BOLD_FONT) {
        f(FONT_BOLD, font->charset, fw_bold, false);
    }
#undef f

    wgs->descent = tm.tmAscent + 1;
    if (wgs->descent >= wgs->font_height)
        wgs->descent = wgs->font_height - 1;

    for (i = 0; i < 3; i++) {
        if (wgs->fonts[i]) {
            if (SelectObject(hdc, wgs->fonts[i]) && GetTextMetrics(hdc, &tm))
                fontsize[i] = (get_font_width(wgs, hdc, &tm) +
                               256 * tm.tmHeight);
            else
                fontsize[i] = -i;
        } else
            fontsize[i] = -i;
    }

    ReleaseDC(wgs->term_hwnd, hdc);

    if (trust_icon != INVALID_HANDLE_VALUE) {
        DestroyIcon(trust_icon);
    }
    trust_icon = LoadImage(hinst, MAKEINTRESOURCE(IDI_MAINICON),
                           IMAGE_ICON, wgs->font_width*2, wgs->font_height,
                           LR_DEFAULTCOLOR);

    if (fontsize[FONT_UNDERLINE] != fontsize[FONT_NORMAL]) {
        wgs->und_mode = UND_LINE;
        DeleteObject(wgs->fonts[FONT_UNDERLINE]);
        wgs->fonts[FONT_UNDERLINE] = 0;
    }

    if (wgs->bold_font_mode == BOLD_FONT &&
        fontsize[FONT_BOLD] != fontsize[FONT_NORMAL]) {
        wgs->bold_font_mode = BOLD_SHADOW;
        DeleteObject(wgs->fonts[FONT_BOLD]);
        wgs->fonts[FONT_BOLD] = 0;
    }
    wgs->fontflag[0] = true;
    wgs->fontflag[1] = true;
    wgs->fontflag[2] = true;

    init_ucs(wgs->conf, &wgs->ucsdata);
}

static void another_font(WinGuiSeat *wgs, int fontno)
{
    int basefont;
    int fw_dontcare, fw_bold, quality;
    int c, w, x;
    bool u;
    char *s;
    FontSpec *font;

    if (fontno < 0 || fontno >= FONT_MAXNO || wgs->fontflag[fontno])
        return;

    basefont = (fontno & ~(FONT_BOLDUND));
    if (basefont != fontno && !wgs->fontflag[basefont])
        another_font(wgs, basefont);

    font = conf_get_fontspec(wgs->conf, CONF_font);

    if (font->isbold) {
        fw_dontcare = FW_BOLD;
        fw_bold = FW_HEAVY;
    } else {
        fw_dontcare = FW_DONTCARE;
        fw_bold = FW_BOLD;
    }

    c = font->charset;
    w = fw_dontcare;
    u = false;
    s = font->name;
    x = wgs->font_width;

    if (fontno & FONT_WIDE)
        x *= 2;
    if (fontno & FONT_NARROW)
        x = (x+1)/2;
    if (fontno & FONT_OEM)
        c = OEM_CHARSET;
    if (fontno & FONT_BOLD)
        w = fw_bold;
    if (fontno & FONT_UNDERLINE)
        u = true;

    quality = conf_get_int(wgs->conf, CONF_font_quality);

    wgs->fonts[fontno] =
        CreateFont(wgs->font_height * (1 + !!(fontno & FONT_HIGH)), x, 0, 0, w,
                   false, u, false, c, OUT_DEFAULT_PRECIS,
                   CLIP_DEFAULT_PRECIS, FONT_QUALITY(quality),
                   DEFAULT_PITCH | FF_DONTCARE, s);

    wgs->fontflag[fontno] = true;
}

static void deinit_fonts(WinGuiSeat *wgs)
{
    int i;
    for (i = 0; i < FONT_MAXNO; i++) {
        if (wgs->fonts[i])
            DeleteObject(wgs->fonts[i]);
        wgs->fonts[i] = 0;
        wgs->fontflag[i] = false;
    }

    if (trust_icon != INVALID_HANDLE_VALUE) {
        DestroyIcon(trust_icon);
    }
    trust_icon = INVALID_HANDLE_VALUE;
}

static void wintw_request_resize(TermWin *tw, int w, int h)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    const struct BackendVtable *vt;
    int width, height;
    int resize_action = conf_get_int(wgs->conf, CONF_resize_action);
    bool deny_resize = false;

    /* Suppress server-originated resizing attempts if local resizing
     * is disabled entirely, or if it's supposed to change
     * rows/columns but the window is maximised. */
    if (resize_action == RESIZE_DISABLED
        || (resize_action == RESIZE_TERM && IsZoomed(wgs->term_hwnd))) {
        deny_resize = true;
    }

    vt = backend_vt_from_proto(be_default_protocol);
    if (vt && vt->flags & BACKEND_RESIZE_FORBIDDEN)
        deny_resize = true;
    if (h == wgs->term->rows && w == wgs->term->cols) deny_resize = true;

    /* We still need to acknowledge a suppressed resize attempt. */
    if (deny_resize) {
        term_resize_request_completed(wgs->term);
        return;
    }

    /* Sanity checks ... */
    {
        RECT ss;
        if (get_fullscreen_rect(wgs, &ss)) {
            /* Make sure the values aren't too big */
            width = (ss.right - ss.left - wgs->extra_width) / 4;
            height = (ss.bottom - ss.top - wgs->extra_height) / 6;

            if (w > width || h > height) {
                term_resize_request_completed(wgs->term);
                return;
            }
            if (w < 15)
                w = 15;
            if (h < 1)
                h = 1;
        }
    }

    if (resize_action != RESIZE_FONT && !IsZoomed(wgs->term_hwnd)) {
        width = wgs->extra_width + wgs->font_width * w;
        height = wgs->extra_height + wgs->font_height * h;

        SetWindowPos(wgs->term_hwnd, NULL, 0, 0, width, height,
                     SWP_NOACTIVATE | SWP_NOCOPYBITS |
                     SWP_NOMOVE | SWP_NOZORDER);
    } else {
        /*
         * If we're resizing by changing the font, we must tell the
         * terminal the new size immediately, so that reset_window
         * will know what to do.
         */
        term_size(wgs->term, h, w, conf_get_int(wgs->conf, CONF_savelines));
        reset_window(wgs, 0);
    }

    term_resize_request_completed(wgs->term);
    InvalidateRect(wgs->term_hwnd, NULL, true);
}

static void recompute_window_offset(WinGuiSeat *wgs)
{
    RECT cr;
    GetClientRect(wgs->term_hwnd, &cr);

    int win_width  = cr.right - cr.left;
    int win_height = cr.bottom - cr.top;

    int new_offset_width = (win_width-wgs->font_width*wgs->term->cols)/2;
    int new_offset_height = (win_height-wgs->font_height*wgs->term->rows)/2;

    if (wgs->offset_width != new_offset_width ||
        wgs->offset_height != new_offset_height) {
        wgs->offset_width = new_offset_width;
        wgs->offset_height = new_offset_height;
        InvalidateRect(wgs->term_hwnd, NULL, true);
    }
}

static void reset_window(WinGuiSeat *wgs, int reinit)
{
    /*
     * This function decides how to resize or redraw when the
     * user changes something.
     *
     * This function doesn't like to change the terminal size but if the
     * font size is locked that may be it's only soluion.
     */
    int win_width, win_height, resize_action, window_border;
    RECT cr, wr;

    /* Current window sizes ... */
    GetWindowRect(wgs->term_hwnd, &wr);
    GetClientRect(wgs->term_hwnd, &cr);

    win_width  = cr.right - cr.left;
    win_height = cr.bottom - cr.top;

    resize_action = conf_get_int(wgs->conf, CONF_resize_action);
    window_border = conf_get_int(wgs->conf, CONF_window_border);

    if (resize_action == RESIZE_DISABLED)
        reinit = 2;

    /* Are we being forced to reload the fonts ? */
    if (reinit>1) {
        deinit_fonts(wgs);
        init_fonts(wgs, 0, 0);
    }

    /* Oh, looks like we're minimised */
    if (win_width == 0 || win_height == 0)
        return;

    /* Is the window out of position ? */
    if (!reinit) {
        recompute_window_offset(wgs);
    }

    if (IsZoomed(wgs->term_hwnd)) {
        /* We're fullscreen, this means we must not change the size of
         * the window so it's the font size or the terminal itself.
         */

        wgs->extra_width = wr.right - wr.left - cr.right + cr.left;
        wgs->extra_height = wr.bottom - wr.top - cr.bottom + cr.top;

        if (resize_action != RESIZE_TERM) {
            if (wgs->font_width != win_width/wgs->term->cols ||
                wgs->font_height != win_height/wgs->term->rows) {
                int fw = (win_width - 2*window_border) / wgs->term->cols;
                int fh = (win_height - 2*window_border) / wgs->term->rows;
                /* In case that subtraction made the font size go
                 * negative in an edge case, bound it below by 1 */
                if (fw < 1) fw = 1;
                if (fh < 1) fh = 1;
                deinit_fonts(wgs);
                init_fonts(wgs, fw, fh);
                wgs->offset_width =
                    (win_width - wgs->font_width*wgs->term->cols) / 2;
                wgs->offset_height =
                    (win_height - wgs->font_height*wgs->term->rows) / 2;
                InvalidateRect(wgs->term_hwnd, NULL, true);
            }
        } else {
            if (wgs->font_width * wgs->term->cols != win_width ||
                wgs->font_height * wgs->term->rows != win_height) {
                /* Our only choice at this point is to change the
                 * size of the terminal; Oh well.
                 */
                term_size(wgs->term,
                          (win_height - 2*window_border) / wgs->font_height,
                          (win_width - 2*window_border) / wgs->font_width,
                          conf_get_int(wgs->conf, CONF_savelines));
                wgs->offset_width =
                    (win_width - window_border - wgs->font_width*wgs->term->cols) / 2;
                wgs->offset_height =
                    (win_height - window_border - wgs->font_height*wgs->term->rows) / 2;
                InvalidateRect(wgs->term_hwnd, NULL, true);
            }
        }
        return;
    }

    /* Resize window after DPI change */
    if (reinit == 3 && p_GetSystemMetricsForDpi && p_AdjustWindowRectExForDpi) {
        RECT rect;
        rect.left = rect.top = 0;
        rect.right = (wgs->font_width * wgs->term->cols);
        if (conf_get_bool(wgs->conf, CONF_scrollbar))
            rect.right += p_GetSystemMetricsForDpi(SM_CXVSCROLL,
                                                   wgs->dpi_info.cur_dpi.x);
        rect.bottom = (wgs->font_height * wgs->term->rows);
        p_AdjustWindowRectExForDpi(
            &rect, GetWindowLongPtr(wgs->term_hwnd, GWL_STYLE),
            FALSE, GetWindowLongPtr(wgs->term_hwnd, GWL_EXSTYLE),
            wgs->dpi_info.cur_dpi.x);
        rect.right += (window_border * 2);
        rect.bottom += (window_border * 2);
        OffsetRect(&wgs->dpi_info.new_wnd_rect,
                   ((wgs->dpi_info.new_wnd_rect.right -
                     wgs->dpi_info.new_wnd_rect.left) -
                    (rect.right - rect.left)) / 2,
                   ((wgs->dpi_info.new_wnd_rect.bottom -
                     wgs->dpi_info.new_wnd_rect.top) -
                    (rect.bottom - rect.top)) / 2);
        SetWindowPos(wgs->term_hwnd, NULL,
                     wgs->dpi_info.new_wnd_rect.left,
                     wgs->dpi_info.new_wnd_rect.top,
                     rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOZORDER);

        InvalidateRect(wgs->term_hwnd, NULL, true);
        return;
    }

    /* Hmm, a force re-init means we should ignore the current window
     * so we resize to the default font size.
     */
    if (reinit>0) {
        wgs->offset_width = wgs->offset_height = window_border;
        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top + wgs->offset_height*2;

        if (win_width != (wgs->font_width*wgs->term->cols +
                          wgs->offset_width*2) ||
            win_height != (wgs->font_height*wgs->term->rows +
                           wgs->offset_height*2)) {

            /* If this is too large windows will resize it to the maximum
             * allowed window size, we will then be back in here and resize
             * the font or terminal to fit.
             */
            SetWindowPos(wgs->term_hwnd, NULL, 0, 0,
                         wgs->font_width*wgs->term->cols + wgs->extra_width,
                         wgs->font_height*wgs->term->rows + wgs->extra_height,
                         SWP_NOMOVE | SWP_NOZORDER);
        }

        InvalidateRect(wgs->term_hwnd, NULL, true);
        return;
    }

    /* Okay the user doesn't want us to change the font so we try the
     * window. But that may be too big for the screen which forces us
     * to change the terminal.
     */
    if ((resize_action == RESIZE_TERM && reinit<=0) ||
        (resize_action == RESIZE_EITHER && reinit<0) ||
        reinit>0) {
        wgs->offset_width = wgs->offset_height = window_border;
        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top + wgs->offset_height*2;

        if (win_width != (wgs->font_width*wgs->term->cols +
                          wgs->offset_width*2) ||
            win_height != (wgs->font_height*wgs->term->rows +
                           wgs->offset_height*2)) {

            RECT ss;
            int width, height;

            get_fullscreen_rect(wgs, &ss);

            width = (ss.right - ss.left - wgs->extra_width) / wgs->font_width;
            height = (ss.bottom - ss.top - wgs->extra_height)/wgs->font_height;

            /* Grrr too big */
            if ( wgs->term->rows > height || wgs->term->cols > width ) {
                if (resize_action == RESIZE_EITHER) {
                    /* Make the font the biggest we can */
                    if (wgs->term->cols > width)
                        wgs->font_width =
                            (ss.right - ss.left - wgs->extra_width) /
                            wgs->term->cols;
                    if (wgs->term->rows > height)
                        wgs->font_height =
                            (ss.bottom - ss.top - wgs->extra_height) /
                            wgs->term->rows;

                    deinit_fonts(wgs);
                    init_fonts(wgs, wgs->font_width, wgs->font_height);

                    width = (ss.right - ss.left - wgs->extra_width) /
                        wgs->font_width;
                    height = (ss.bottom - ss.top - wgs->extra_height) /
                        wgs->font_height;
                } else {
                    if ( height > wgs->term->rows ) height = wgs->term->rows;
                    if ( width > wgs->term->cols )  width = wgs->term->cols;
                    term_size(wgs->term, height, width,
                              conf_get_int(wgs->conf, CONF_savelines));
                }
            }

            SetWindowPos(wgs->term_hwnd, NULL, 0, 0,
                         wgs->font_width*wgs->term->cols + wgs->extra_width,
                         wgs->font_height*wgs->term->rows + wgs->extra_height,
                         SWP_NOMOVE | SWP_NOZORDER);

            InvalidateRect(wgs->term_hwnd, NULL, true);
        }
        return;
    }

    /* We're allowed to or must change the font but do we want to ?  */

    if (wgs->font_width != (win_width-window_border*2)/wgs->term->cols ||
        wgs->font_height != (win_height-window_border*2)/wgs->term->rows) {

        deinit_fonts(wgs);
        init_fonts(wgs, (win_width-window_border*2)/wgs->term->cols,
                   (win_height-window_border*2)/wgs->term->rows);
        wgs->offset_width = (win_width-wgs->font_width*wgs->term->cols)/2;
        wgs->offset_height = (win_height-wgs->font_height*wgs->term->rows)/2;

        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top + wgs->offset_height*2;

        InvalidateRect(wgs->term_hwnd, NULL, true);
    }
}

static void set_input_locale(WinGuiSeat *wgs, HKL kl)
{
    char lbuf[20];

    GetLocaleInfo(LOWORD(kl), LOCALE_IDEFAULTANSICODEPAGE,
                  lbuf, sizeof(lbuf));

    wgs->kbd_codepage = atoi(lbuf);
}

static void click(WinGuiSeat *wgs, Mouse_Button b, int x, int y,
                  bool shift, bool ctrl, bool alt)
{
    int thistime = GetMessageTime();

    if (wgs->send_raw_mouse &&
        !(shift && conf_get_bool(wgs->conf, CONF_mouse_override))) {
        wgs->lastbtn = MBT_NOTHING;
        term_mouse(wgs->term, b, translate_button(wgs, b), MA_CLICK,
                   x, y, shift, ctrl, alt);
        return;
    }

    if (wgs->lastbtn == b && thistime - wgs->lasttime < wgs->dbltime) {
        wgs->lastact = (wgs->lastact == MA_CLICK ? MA_2CLK :
                   wgs->lastact == MA_2CLK ? MA_3CLK :
                   wgs->lastact == MA_3CLK ? MA_CLICK : MA_NOTHING);
    } else {
        wgs->lastbtn = b;
        wgs->lastact = MA_CLICK;
    }
    if (wgs->lastact != MA_NOTHING)
        term_mouse(wgs->term, b, translate_button(wgs, b), wgs->lastact,
                   x, y, shift, ctrl, alt);
    wgs->lasttime = thistime;
}

/*
 * Translate a raw mouse button designation (LEFT, MIDDLE, RIGHT)
 * into a cooked one (SELECT, EXTEND, PASTE).
 */
static Mouse_Button translate_button(WinGuiSeat *wgs, Mouse_Button button)
{
    if (button == MBT_LEFT)
        return MBT_SELECT;
    if (button == MBT_MIDDLE)
        return conf_get_int(wgs->conf, CONF_mouse_is_xterm) == MOUSE_XTERM ?
            MBT_PASTE : MBT_EXTEND;
    if (button == MBT_RIGHT)
        return conf_get_int(wgs->conf, CONF_mouse_is_xterm) == MOUSE_XTERM ?
            MBT_EXTEND : MBT_PASTE;
    return 0;                          /* shouldn't happen */
}

static void show_mouseptr(WinGuiSeat *wgs, bool show)
{
    /* NB that the counter in ShowCursor() is also frobbed by
     * update_mouse_pointer() */
    static bool cursor_visible = true;
    if (wgs) {
        if (!conf_get_bool(wgs->conf, CONF_hide_mouseptr))
            show = true; /* hiding mouse pointer disabled in Conf */
    } else {
        /*
         * You can pass wgs==NULL if you want to _show_ the pointer
         * rather than hiding it, because that's never disallowed.
         */
        assert(show);
    }
    if (cursor_visible && !show)
        ShowCursor(false);
    else if (!cursor_visible && show)
        ShowCursor(true);
    cursor_visible = show;
}

static bool is_alt_pressed(void)
{
    BYTE keystate[256];
    int r = GetKeyboardState(keystate);
    if (!r)
        return false;
    if (keystate[VK_MENU] & 0x80)
        return true;
    if (keystate[VK_RMENU] & 0x80)
        return true;
    return false;
}

static void exit_callback(void *vctx)
{
    WinGuiSeat *wgs = (WinGuiSeat *)vctx;
    int exitcode, close_on_exit;

    if (!wgs->session_closed &&
        (exitcode = backend_exitcode(wgs->backend)) >= 0) {
        close_on_exit = conf_get_int(wgs->conf, CONF_close_on_exit);
        /* Abnormal exits will already have set session_closed and taken
         * appropriate action. */
        if (close_on_exit == FORCE_ON ||
            (close_on_exit == AUTO && exitcode != INT_MAX)) {
            PostQuitMessage(0);
        } else {
            queue_toplevel_callback(close_session, wgs);
            wgs->session_closed = true;
            /* exitcode == INT_MAX indicates that the connection was closed
             * by a fatal error, so an error box will be coming our way and
             * we should not generate this informational one. */
            if (exitcode != INT_MAX && exitcode != 0) {
                /*
                 * cn: 仅在远端会话异常结束时提醒（exitcode 非 0）。
                 * 正常退出（如设备 CLI 里 q/quit，exitcode == 0）不再弹
                 * 「远程主机意外关闭了连接」——那文案把正常断开也说成
                 * 意外，误导；连接已断开的状态由标题栏「（已离线）」
                 * 表达，窗口仍按 close_on_exit=FORCE_OFF 保留。
                 *
                 * cn: close_session 是排队回调，弹框前先同步把标题切到
                 * 「已离线」，别让弹框期间的状态停在「（在线）」。
                 */
                char *msg = dupprintf("远程主机会话已结束（退出码 %d）。",
                                      exitcode);
                cn_set_offline_title(wgs);
                show_mouseptr(wgs, true);
                cn_message_box(wgs->term_hwnd, msg, appname,
                           MB_OK | MB_ICONINFORMATION);
                sfree(msg);
            }
        }
    }
}

static void win_seat_notify_remote_exit(Seat *seat)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    queue_toplevel_callback(exit_callback, wgs);
}

/*
 * cn: SSH 握手（KEX + 认证）完成、主会话通道打开时被调用。
 * 标题从「正在连接...」切「（在线）」；自定义标题（CONF_wintitle
 * 非自动生成）仍由 term_setup_window_titles 优先采用，行为不变。
 *
 * 2026-11-10：正常登录流程下标题早在第一个登录提示出现时就已经
 * 切好了（见 win_seat_get_userpass_input），这里仍保留一次重设，
 * 覆盖免认证路径（CONF_ssh_no_userauth / 代理认证后直连 / 连接
 * 共享复用）——那些情况不会走 get_userpass_input，只有这个通知
 * 能触发切换。重复设置同一标题无副作用。
 */
static void win_seat_notify_session_started(Seat *seat)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    wgs->title_switched_online = true;
    term_setup_window_titles(wgs->term, wgs->title_hostname,
                             wgs->title_port);
}

static void conf_cache_data(WinGuiSeat *wgs)
{
    /* Cache some items from conf to speed lookups in very hot code */
    wgs->cursor_type = conf_get_int(wgs->conf, CONF_cursor_type);
    wgs->vtmode = conf_get_int(wgs->conf, CONF_vtmode);
}

static const int clips_system[] = { CLIP_SYSTEM };

static HDC make_hdc(WinGuiSeat *wgs)
{
    HDC hdc;

    if (!wgs->term_hwnd)
        return NULL;

    hdc = GetDC(wgs->term_hwnd);
    if (!hdc)
        return NULL;

    SelectPalette(hdc, wgs->pal, false);
    return hdc;
}

static void free_hdc(WinGuiSeat *wgs, HDC hdc)
{
    assert(wgs->term_hwnd);
    SelectPalette(hdc, GetStockObject(DEFAULT_PALETTE), false);
    ReleaseDC(wgs->term_hwnd, hdc);
}

static void wm_size_resize_term(WinGuiSeat *wgs, LPARAM lParam)
{
    int width = LOWORD(lParam);
    int height = HIWORD(lParam);
    int border_size = conf_get_int(wgs->conf, CONF_window_border);

    int w = (width - border_size*2) / wgs->font_width;
    int h = (height - border_size*2) / wgs->font_height;

    if (w < 1) w = 1;
    if (h < 1) h = 1;

    if (wgs->resizing) {
        /*
         * Reflow at every intermediate width, so that the text re-wraps
         * while the user is still dragging, instead of only when the
         * mouse button comes up. The back end is kept quiet until the
         * drag ends (see WM_ENTERSIZEMOVE / WM_EXITSIZEMOVE), so the
         * server still only hears about one final size and a drag back
         * and forth doesn't spray window-change requests at it.
         */
        wgs->need_backend_resize = true;
    }
    term_size(wgs->term, h, w,
              conf_get_int(wgs->conf, CONF_savelines));
    if (wgs->resizing) {
        /*
         * While Windows runs its modal size-move loop, gui_main_loop()
         * is not being called, so run_toplevel_callbacks() does not run
         * either - and the update term_size() queued sits there until
         * the drag ends. That is precisely the "text only reflows when
         * you let go of the mouse" symptom. term_update() repaints
         * synchronously, so the re-wrap is visible mid-drag.
         */
        term_update(wgs->term);
    }
    conf_set_int(wgs->conf, CONF_height, h);
    conf_set_int(wgs->conf, CONF_width, w);
}

/*
 * Write the terminal dimensions the user left the window at back to the
 * default session, so the next run comes up at that size instead of the
 * one it was configured with.
 *
 * Only the row and column counts are stored: the pixel size is derived
 * from them plus the font metrics and border, so the window still opens
 * at its configured position rather than wherever it happened to be
 * dragged. A maximised window is skipped, since its row and column
 * counts describe the current monitor rather than a size the user chose.
 */
static void save_window_size(WinGuiSeat *wgs, HWND hwnd)
{
    char *errmsg = NULL;
    settings_w *handle;

    if (IsZoomed(hwnd))
        return;

    handle = open_settings_w("", &errmsg);
    if (!handle) {
        sfree(errmsg);
        return;
    }

    write_setting_i(handle, "TermWidth",
                    conf_get_int(wgs->conf, CONF_width));
    write_setting_i(handle, "TermHeight",
                    conf_get_int(wgs->conf, CONF_height));
    close_settings_w(handle);
}

struct reconfig_apply_ctx {
    WinGuiSeat *wgs;
    HWND hwnd;
    Conf *applied;               /* settings the session is running with */
};

/*
 * Adopt the settings currently held in wgs->conf into the live
 * session. Called when the user hits Apply in the mid-session Change
 * Settings box (which stays open), and again if the box is closed
 * normally. ctx->applied tracks the state actually in effect, so that
 * cancelling the box reverts to it.
 */
static void reconfig_apply(void *vctx)
{
    struct reconfig_apply_ctx *ctx = (struct reconfig_apply_ctx *)vctx;
    WinGuiSeat *wgs = ctx->wgs;
    HWND hwnd = ctx->hwnd;
    Conf *prev_conf = ctx->applied;
    int resize_action, init_lvl = 1;

    conf_cache_data(wgs);

    resize_action = conf_get_int(wgs->conf, CONF_resize_action);
    {
        /* Disable full-screen if resizing forbidden */
        int i;
        for (i = 0; i < lenof(wgs->popup_menus); i++)
            EnableMenuItem(wgs->popup_menus[i].menu, IDM_FULLSCREEN,
                           MF_BYCOMMAND |
                           (resize_action == RESIZE_DISABLED
                            ? MF_GRAYED : MF_ENABLED));
        /* Gracefully unzoom if necessary */
        if (IsZoomed(hwnd) && (resize_action == RESIZE_DISABLED))
            ShowWindow(hwnd, SW_RESTORE);
    }

    /* Pass new config data to the logging module */
    log_reconfig(wgs->logctx, wgs->conf);

    sfree(wgs->logpal);
    /*
     * Flush the line discipline's edit buffer in the
     * case where local editing has just been disabled.
     */
    if (wgs->ldisc) {
        ldisc_configure(wgs->ldisc, wgs->conf);
        ldisc_echoedit_update(wgs->ldisc);
    }

    if (conf_get_bool(wgs->conf, CONF_system_colour) !=
        conf_get_bool(prev_conf, CONF_system_colour))
        term_notify_palette_changed(wgs->term);

    /* Pass new config data to the terminal */
    term_reconfig(wgs->term, wgs->conf);
    setup_clipboards(wgs->term, wgs->conf);

    /* Reinitialise the colour palette, in case the terminal
     * just read new settings out of Conf */
    if (wgs->pal)
        DeleteObject(wgs->pal);
    wgs->logpal = NULL;
    wgs->pal = NULL;
    init_palette(wgs);

    /* Pass new config data to the back end */
    if (wgs->backend)
        backend_reconfig(wgs->backend, wgs->conf);

    /* Screen size changed ? */
    if (conf_get_int(wgs->conf, CONF_height) !=
        conf_get_int(prev_conf, CONF_height) ||
        conf_get_int(wgs->conf, CONF_width) !=
        conf_get_int(prev_conf, CONF_width) ||
        conf_get_int(wgs->conf, CONF_savelines) !=
        conf_get_int(prev_conf, CONF_savelines) ||
        resize_action == RESIZE_FONT ||
        (resize_action == RESIZE_EITHER && IsZoomed(hwnd)) ||
        resize_action == RESIZE_DISABLED)
        term_size(wgs->term, conf_get_int(wgs->conf, CONF_height),
                  conf_get_int(wgs->conf, CONF_width),
                  conf_get_int(wgs->conf, CONF_savelines));

    /* Enable or disable the scroll bar, etc */
    {
        LONG nflg, flag = GetWindowLongPtr(hwnd, GWL_STYLE);
        LONG nexflag, exflag =
            GetWindowLongPtr(hwnd, GWL_EXSTYLE);

        nexflag = exflag;
        if (conf_get_bool(wgs->conf, CONF_alwaysontop) !=
            conf_get_bool(prev_conf, CONF_alwaysontop)) {
            if (conf_get_bool(wgs->conf, CONF_alwaysontop)) {
                nexflag |= WS_EX_TOPMOST;
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE);
            } else {
                nexflag &= ~(WS_EX_TOPMOST);
                SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE);
            }
        }
        if (conf_get_bool(wgs->conf, CONF_sunken_edge))
            nexflag |= WS_EX_CLIENTEDGE;
        else
            nexflag &= ~(WS_EX_CLIENTEDGE);

        nflg = flag;
        if (conf_get_bool(wgs->conf, is_full_screen(wgs) ?
                          CONF_scrollbar_in_fullscreen :
                          CONF_scrollbar))
            nflg |= WS_VSCROLL;
        else
            nflg &= ~WS_VSCROLL;

        if (resize_action == RESIZE_DISABLED ||
            is_full_screen(wgs))
            nflg &= ~WS_THICKFRAME;
        else
            nflg |= WS_THICKFRAME;

        if (resize_action == RESIZE_DISABLED)
            nflg &= ~WS_MAXIMIZEBOX;
        else
            nflg |= WS_MAXIMIZEBOX;

        if (nflg != flag || nexflag != exflag) {
            if (nflg != flag)
                SetWindowLongPtr(hwnd, GWL_STYLE, nflg);
            if (nexflag != exflag)
                SetWindowLongPtr(hwnd, GWL_EXSTYLE, nexflag);

            SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                         SWP_NOACTIVATE | SWP_NOCOPYBITS |
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_FRAMECHANGED);

            init_lvl = 2;
        }
    }

    /* Oops */
    if (resize_action == RESIZE_DISABLED && IsZoomed(hwnd)) {
        force_normal(hwnd);
        init_lvl = 2;
    }

    {
        FontSpec *font = conf_get_fontspec(wgs->conf, CONF_font);
        FontSpec *prev_font = conf_get_fontspec(prev_conf,
                                                CONF_font);

        if (!strcmp(font->name, prev_font->name) ||
            !strcmp(conf_get_str(wgs->conf, CONF_line_codepage),
                    conf_get_str(prev_conf, CONF_line_codepage)) ||
            font->isbold != prev_font->isbold ||
            font->height != prev_font->height ||
            font->charset != prev_font->charset ||
            conf_get_int(wgs->conf, CONF_font_quality) !=
            conf_get_int(prev_conf, CONF_font_quality) ||
            conf_get_int(wgs->conf, CONF_vtmode) !=
            conf_get_int(prev_conf, CONF_vtmode) ||
            conf_get_int(wgs->conf, CONF_bold_style) !=
            conf_get_int(prev_conf, CONF_bold_style) ||
            resize_action == RESIZE_DISABLED ||
            resize_action == RESIZE_EITHER ||
            resize_action != conf_get_int(prev_conf,
                                          CONF_resize_action))
            init_lvl = 2;
    }

    InvalidateRect(hwnd, NULL, true);
    reset_window(wgs, init_lvl);

    /*
     * The main event loop is not running while the config box is
     * modal, so anything the terminal deferred (window title, palette,
     * cursor shape) would not show up until the box closed. Flush it
     * now, so that hitting Apply has a visible effect straight away.
     */
    term_update(wgs->term);

    /*
     * cn: 会话设置里可能改了本地 F 键绑定，菜单括号提示要当场跟着变，
     * 不能等重开窗口（2026-12-01 主人要求实时联动）。
     */
    cn_sync_fkey_menu_labels(wgs);

    /* These settings are now what a subsequent cancel reverts to. */
    conf_free(ctx->applied);
    ctx->applied = conf_copy(wgs->conf);
}

/*
 * 轮廓模式兜底用的持久标记。
 *
 * 系统关闭「拖动时显示窗口内容」时，我们在按下边框那一刻把开关临时打开，
 * 让 Windows 走全量拖动、实时重排才能生效。正常路径下 WM_EXITSIZEMOVE
 * 会把它恢复。但如果进程在拖动中途被强杀，恢复逻辑跑不到，开关会卡在
 * 打开状态。
 *
 * 这个标记写在注册表里，值本身是「哪个 PID 开的」，于是：
 *   - 下次启动时发现标记存在，说明上次没干净收尾，把开关恢复回去；
 *   - 用 PID 而不是简单的 0/1，是为了同一时刻有多个 PuTTY 窗口时，
 *     只有一个负责恢复，不会互相抢。
 */
#define OUTLINE_MARKER_KEY "Software\\PuTTY-CN"
#define OUTLINE_MARKER_VALUE "OutlineDragFull"
#define OUTLINE_HINT_VALUE "DragFullHintShown"

static void outline_set_marker(bool on)
{
    HKEY key;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, OUTLINE_MARKER_KEY, 0, NULL,
                        0, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS)
        return;
    if (on) {
        DWORD pid = GetCurrentProcessId();
        RegSetValueExA(key, OUTLINE_MARKER_VALUE, 0, REG_DWORD,
                       (const BYTE *)&pid, sizeof(pid));
    } else {
        RegDeleteValueA(key, OUTLINE_MARKER_VALUE);
    }
    RegCloseKey(key);
}

/*
 * 判断上次是否留下了未清理的开关标记。
 */
static bool outline_marker_present(void)
{
    HKEY key;
    DWORD pid = 0, size = sizeof(pid), type = 0;
    bool present = false;

    if (RegOpenKeyExA(HKEY_CURRENT_USER, OUTLINE_MARKER_KEY, 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;

    if (RegQueryValueExA(key, OUTLINE_MARKER_VALUE, NULL, &type,
                         (BYTE *)&pid, &size) == ERROR_SUCCESS &&
        type == REG_DWORD)
        present = true;

    RegCloseKey(key);
    return present;
}

/*
 * 启动时清理上次遗留的开关状态。只在标记存在、且当前生效值确实是
 * 「打开」时才动手，避免误改用户本来就想要的设置。
 */
static void restore_drag_full_on_startup(void)
{
    HKEY key;
    DWORD pid = 0, size = sizeof(pid), type = 0;
    BOOL drag_full = TRUE;

    if (RegOpenKeyExA(HKEY_CURRENT_USER, OUTLINE_MARKER_KEY, 0,
                      KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;

    if (RegQueryValueExA(key, OUTLINE_MARKER_VALUE, NULL, &type,
                         (BYTE *)&pid, &size) != ERROR_SUCCESS ||
        type != REG_DWORD) {
        RegCloseKey(key);
        return;
    }

    /*
     * 标记还在，说明上次没能正常收尾。若生效值仍为「打开」，就把它
     * 恢复成「关闭」—— 那正是用户原本的设置，我们才有必要临时打开。
     */
    if (SystemParametersInfo(SPI_GETDRAGFULLWINDOWS, 0, &drag_full, 0) &&
        drag_full)
        SystemParametersInfo(SPI_SETDRAGFULLWINDOWS, 0, NULL, SPIF_SENDCHANGE);

    RegDeleteValueA(key, OUTLINE_MARKER_VALUE);
    RegCloseKey(key);
}

/*
 * 启动时的系统设置自检提示。
 *
 * 系统关闭「拖动时显示窗口内容」会让终端拖动时只画虚线轮廓、松手才折行。
 * 这个现象很容易被误判成程序缺陷（本机就为此排查了好几轮），所以在用户
 * 第一次遇到时明确告知一句，并顺手给出「打开该设置」的入口。
 *
 * 提示只出现一次：处理完（无论用户点了哪个按钮）就在注册表里落一个标记，
 * 之后不再打扰。改回设置后若又被别的工具改掉，用户已经知情，程序也不必
 * 反复提醒。
 */
static bool outline_hint_shown(void)
{
    HKEY key;
    DWORD val = 0, size = sizeof(val), type = 0;
    bool shown = false;

    if (RegOpenKeyExA(HKEY_CURRENT_USER, OUTLINE_MARKER_KEY, 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;

    if (RegQueryValueExA(key, OUTLINE_HINT_VALUE, NULL, &type,
                         (BYTE *)&val, &size) == ERROR_SUCCESS &&
        type == REG_DWORD && val)
        shown = true;

    RegCloseKey(key);
    return shown;
}

static void outline_hint_mark_shown(void)
{
    HKEY key;
    DWORD val = 1;

    if (RegCreateKeyExA(HKEY_CURRENT_USER, OUTLINE_MARKER_KEY, 0, NULL,
                        0, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS)
        return;
    RegSetValueExA(key, OUTLINE_HINT_VALUE, 0, REG_DWORD,
                   (const BYTE *)&val, sizeof(val));
    RegCloseKey(key);
}

/*
 * 把「拖动时显示窗口内容」重新打开，并同步写回注册表持久副本。
 *
 * 这里和拖动期间的临时开关不同：这是用户在提示框里主动选择的修复，
 * 属于用户意愿，必须带 SPIF_UPDATEINIFILE 落到注册表，否则下次开机
 * 又被拉回关闭状态。
 *
 * 实测（见 reports 第十二节）：SPI_SET 带 UPDATEINIFILE 会同步写
 * HKCU\Control Panel\Desktop 的 DragFullWindows 键，但完全不碰
 * UserPreferencesMask；反过来单独改 UserPreferencesMask 的对应位对
 * SPI 生效值也没有任何影响。因此这里只依赖 SPI_SET 这一条路径，
 * 不再额外改掩码。
 */
static bool outline_hint_enable(void)
{
    return SystemParametersInfo(SPI_SETDRAGFULLWINDOWS, 1, NULL,
                                SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != 0;
}

static void outline_show_hint(HWND hwnd)
{
    BOOL drag_full = TRUE;
    int ret;

    /*
     * 只在「系统设置确实是关闭状态」且「此前没提示过」时才弹。
     * 用户本来就开着这项设置的话，一切正常，没什么好说的。
     */
    if (outline_hint_shown())
        return;
    if (!SystemParametersInfo(SPI_GETDRAGFULLWINDOWS, 0, &drag_full, 0) ||
        drag_full)
        return;

    outline_hint_mark_shown();

    ret = cn_message_box(hwnd,
                     "系统当前关闭了「拖动时显示窗口内容」。\n\n"
                     "这会让窗口在拖动边框时只显示虚线轮廓，"
                     "终端文字要等松手后才重新排版，而不是随拖动实时折行。\n\n"
                     "是否现在打开该设置？\n"
                     "（选择「否」也不影响使用，拖动期间程序会临时启用它，"
                     "松手后自动还原。）",
                     "拖动实时重排提示",
                     MB_ICONINFORMATION | MB_YESNO | MB_DEFBUTTON1);

    if (ret == IDYES && !outline_hint_enable())
        cn_message_box(hwnd, "打开设置失败，请手动在"
                   "「系统属性 - 高级 - 性能设置 - 视觉效果」中"
                   "勾选「拖动时显示窗口内容」。",
                   "拖动实时重排提示", MB_ICONWARNING | MB_OK);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT message,
                                WPARAM wParam, LPARAM lParam)
{
    HDC hdc;
    int resize_action;
    WinGuiSeat *wgs = (WinGuiSeat *)GetWindowLongPtr(hwnd, GWLP_USERDATA);

    switch (message) {
      case WM_NCLBUTTONDOWN:
        /*
         * 系统关闭「拖动时显示窗口内容」(SPI_GETDRAGFULLWINDOWS == 0) 时，
         * 拖动边框期间 Windows 只画虚线轮廓，窗口尺寸不变、不发 WM_SIZE，
         * 挂在 WM_SIZE 上的实时重排便永远等不到触发点，表现为「松手之后
         * 才折行」。
         *
         * 兜底做法：在用户按下非客户区（标题栏/边框）的那一刻把该开关
         * 临时打开，让 Windows 走正常的全量拖动路径，实时重排自然生效。
         *
         * 时机很关键 —— 实测表明系统在 modal 拖动循环启动时就确定了本次
         * 拖动采用轮廓还是全量模式，等到 WM_ENTERSIZEMOVE 再改已经无效，
         * 必须赶在 DefWindowProc 处理这条按下消息之前改。
         *
         * 写入只带 SPIF_SENDCHANGE，不带 SPIF_UPDATEINIFILE：实测这样只改
         * 内存中的生效值，不碰注册表 DragFullWindows 与 UserPreferencesMask，
         * 不会污染用户设置，也不影响下次开机。恢复见 WM_EXITSIZEMOVE。
         */
        /*
         * 只处理缩放边框，不含 HTCAPTION：拖动标题栏是移动窗口，不改变
         * 尺寸，也就没有重排需求；而且移动的 modal 循环退出时序与缩放
         * 不同，实测会漏掉 WM_EXITSIZEMOVE，把开关留在打开状态。
         */
        if (!wgs->outline_resize &&
            (wParam == HTLEFT || wParam == HTRIGHT ||
             wParam == HTTOP || wParam == HTBOTTOM || wParam == HTTOPLEFT ||
             wParam == HTTOPRIGHT || wParam == HTBOTTOMLEFT ||
             wParam == HTBOTTOMRIGHT)) {
            BOOL drag_full = TRUE;
            if (SystemParametersInfo(SPI_GETDRAGFULLWINDOWS, 0,
                                     &drag_full, 0) && !drag_full) {
                wgs->outline_resize = true;
                /*
                 * 先落一个持久标记再改开关。万一进程在拖动中途被强杀，
                 * WM_EXITSIZEMOVE / WM_DESTROY 都跑不到，开关会卡在打开
                 * 状态；下次启动时凭这个标记把它恢复回去（见
                 * restore_drag_full_on_startup）。
                 */
                outline_set_marker(true);
                SystemParametersInfo(SPI_SETDRAGFULLWINDOWS, 1, NULL,
                                     SPIF_SENDCHANGE);
            }
        }
        break;
      case WM_CREATE:
        /*
         * 排一条自检提示到消息队列末尾，等首屏画完、窗口真正露出来再弹。
         * 直接在 WM_CREATE 里弹模态框会把创建流程卡住，窗口迟迟不显示。
         */
        PostMessage(hwnd, WM_OUTLINE_HINT, 0, 0);
        break;
      case WM_OUTLINE_HINT:
        outline_show_hint(hwnd);
        return 0;
      case WM_CLOSE: {
        char *title, *msg, *additional = NULL;
        show_mouseptr(wgs, true);
        title = dupprintf("%s 退出确认", appname);
        if (wgs->backend && wgs->backend->vt->close_warn_text) {
            additional = wgs->backend->vt->close_warn_text(wgs->backend);
        }
        msg = dupprintf("确定要关闭本会话吗？%s%s",
                        additional ? "\n" : "",
                        additional ? additional : "");
        if (wgs->session_closed ||
            !conf_get_bool(wgs->conf, CONF_warn_on_close) ||
            cn_message_box(hwnd, msg, title,
                       MB_ICONWARNING | MB_OKCANCEL | MB_DEFBUTTON1)
            == IDOK)
            DestroyWindow(hwnd);
        sfree(title);
        sfree(msg);
        sfree(additional);
        return 0;
      }
      case WM_DESTROY:
        if (wgs && wgs->imc)
            ImmAssociateContext(hwnd, wgs->imc);
        if (wgs)
            save_window_size(wgs, hwnd);
        /*
         * cn: 提示条先收掉。它的窗口过程通过 GWLP_USERDATA 反向持有
         * wgs->toast 的地址，wgs 一旦释放再被 WM_TIMER 碰到就是悬空。
         */
        if (wgs)
            cn_toast_destroy(&wgs->toast);
        /*
         * 拖动过程中若走到这里（例如拖动时程序被要求退出），把临时
         * 打开的「拖动时显示窗口内容」恢复回去，别给用户留下被改过的
         * 系统设置。正常路径下 WM_EXITSIZEMOVE 已经恢复过，
         * outline_resize 此时为 false，这里不会重复写。
         */
        if (wgs && wgs->outline_resize) {
            wgs->outline_resize = false;
            SystemParametersInfo(SPI_SETDRAGFULLWINDOWS, 0, NULL,
                                 SPIF_SENDCHANGE);
            outline_set_marker(false);
        }
        show_mouseptr(wgs, true);
        PostQuitMessage(0);
        return 0;
      case WM_INITMENUPOPUP:
        if ((HMENU)wParam == wgs->savedsess_menu) {
            /* About to pop up Saved Sessions sub-menu.
             * Refresh the session list. */
            get_sesslist(&sesslist, false); /* free */
            get_sesslist(&sesslist, true);
            update_savedsess_menu(wgs);
            return 0;
        }
        break;
      case WM_COMMAND:
      case WM_SYSCOMMAND:
        switch (wParam & ~0xF) {       /* low 4 bits reserved to Windows */
          case SC_VSCROLL:
          case SC_HSCROLL:
            if (message == WM_SYSCOMMAND) {
                /* As per the long comment in WM_VSCROLL handler: give
                 * this message the default handling, which starts a
                 * subsidiary message loop, but set a flag so that
                 * when we're re-entered from that loop, scroll events
                 * within an interactive scrollbar-drag can be handled
                 * differently. */
                wgs->in_scrollbar_loop = true;
                LRESULT result = sw_DefWindowProc(
                    hwnd, message, wParam, lParam);
                wgs->in_scrollbar_loop = false;
                return result;
            }
            break;
          case IDM_SHOWLOG:
            showeventlog(hwnd);
            break;
          case IDM_XFER:
            /*
             * 文件传输：另开一条独立 SFTP 连接，不碰当前终端会话。
             * 传 conf 而不是 wgs->conf，是为了让传输层自己复制一份，
             * 免得它改配置（它确实会改）影响到终端这边。
             *
             * cn: 打开失败时底层只返回错误文案，提示由本窗口（可见）
             * 弹出，避免隐藏 owner 的模态框把消息循环堵死，见
             * sftp_window_open 的注释。
             */
            {
                char *err = sftp_window_open(wgs->conf, hwnd);
                if (err) {
                    cn_message_box(hwnd, err, "文件传输",
                               MB_ICONERROR | MB_OK | MB_SETFOREGROUND);
                    sfree(err);
                }
            }
            break;
          case IDM_NEWSESS:
          case IDM_DUPSESS:
          case IDM_SAVEDSESS: {
            wchar_t wb[2048];
            char *cl;
            const char *argprefix;
            bool inherit_handles;
            STARTUPINFOW si;
            PROCESS_INFORMATION pi;
            HANDLE filemap = NULL;

            if (restricted_acl())
                argprefix = "&R";
            else
                argprefix = "";

            if (wParam == IDM_DUPSESS) {
                /*
                 * Allocate a file-mapping memory chunk for the
                 * config structure.
                 */
                SECURITY_ATTRIBUTES sa;
                strbuf *serbuf;
                void *p;
                int size;

                serbuf = strbuf_new();
                conf_serialise(BinarySink_UPCAST(serbuf), wgs->conf);
                size = serbuf->len;

                sa.nLength = sizeof(sa);
                sa.lpSecurityDescriptor = NULL;
                sa.bInheritHandle = true;
                filemap = CreateFileMapping(INVALID_HANDLE_VALUE,
                                            &sa,
                                            PAGE_READWRITE,
                                            0, size, NULL);
                if (filemap && filemap != INVALID_HANDLE_VALUE) {
                    p = MapViewOfFile(filemap, FILE_MAP_WRITE, 0, 0, size);
                    if (p) {
                        memcpy(p, serbuf->s, size);
                        UnmapViewOfFile(p);
                    }
                }

                strbuf_free(serbuf);
                inherit_handles = true;
                cl = dupprintf("putty %s&%p:%u", argprefix,
                               filemap, (unsigned)size);
            } else if (wParam == IDM_SAVEDSESS) {
                unsigned int sessno = ((lParam - IDM_SAVED_MIN)
                                       / MENU_SAVED_STEP) + 1;
                if (sessno < (unsigned)sesslist.nsessions) {
                    const char *session = sesslist.sessions[sessno];
                    cl = dupprintf("putty %s@%s", argprefix, session);
                    inherit_handles = false;
                } else
                    break;
            } else /* IDM_NEWSESS */ {
                cl = dupprintf("putty%s%s",
                               *argprefix ? " " : "",
                               argprefix);
                inherit_handles = false;
            }

            GetModuleFileNameW(NULL, wb, lenof(wb) - 1);
            si.cb = sizeof(si);
            si.lpReserved = NULL;
            si.lpDesktop = NULL;
            si.lpTitle = NULL;
            si.dwFlags = 0;
            si.cbReserved2 = 0;
            si.lpReserved2 = NULL;
            wchar_t *wcl = dup_mb_to_wc(CP_UTF8, cl);
            CreateProcessW(wb, wcl, NULL, NULL, inherit_handles,
                           NORMAL_PRIORITY_CLASS, NULL, NULL, &si, &pi);
            sfree(wcl);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);

            if (filemap)
                CloseHandle(filemap);
            sfree(cl);
            break;
          }
          case IDM_RESTART:
            if (!wgs->backend) {
                lp_eventlog(&wgs->logpolicy, "----- 会话已重启 -----");
                term_pwron(wgs->term, false);
                start_backend(wgs);
                cn_toast_notify(wgs, "正在重启会话");
            }

            break;
          case IDM_LOGSTART:
            /*
             * cn: 运行中开始记录日志（2026-11-09 主人要求）。
             *
             * 做法是往窗口自己那份 Conf 里写 logtype/logfilename，再让
             * log_reconfig 把新值搬进 LogContext —— 这是运行时改日志的
             * 唯一正确通路：直接 logfopen 用的是 LogContext 里缓存的
             * logtype，不改 conf 它还是 0，一个字节都不会写。
             *
             * 文件名每次现生成（主机名_年月日_时分秒.log，落桌面），
             * 这样中途开停不会覆盖上一次的产物。
             */
            if (wgs->backend && wgs->logctx &&
                log_get_logtype(wgs->logctx) == 0) {
                char *path = cn_log_path_for_runtime(wgs->conf);
                Filename *fn = filename_from_str(path);
                lp_eventlog(&wgs->logpolicy, "----- 开始记录会话日志 -----");
                conf_set_int(wgs->conf, CONF_logtype, LGTYP_ASCII);
                conf_set_int(wgs->conf, CONF_logxfovr, LGXF_APN);
                conf_set_filename(wgs->conf, CONF_logfilename, fn);
                filename_free(fn);
                sfree(path);
                log_reconfig(wgs->logctx, wgs->conf);
                cn_sync_log_menu(wgs);
                cn_toast_notify(wgs, "已开始记录会话日志");
            }
            break;
          case IDM_LOGSTOP:
            /*
             * cn: 运行中停止记录日志。把 conf 里的 logtype 归零再走
             * log_reconfig，它会先 logfclose 再按新值决定要不要重开；
             * 归零后就不会重开，文件句柄随之释放，内容落盘。
             */
            if (wgs->logctx && log_get_logtype(wgs->logctx) > 0) {
                lp_eventlog(&wgs->logpolicy, "----- 停止记录会话日志 -----");
                conf_set_int(wgs->conf, CONF_logtype, LGTYP_NONE);
                log_reconfig(wgs->logctx, wgs->conf);
                cn_sync_log_menu(wgs);
                cn_toast_notify(wgs, "已停止记录会话日志");
            }
            break;
          case IDM_RECONF: {
            struct reconfig_apply_ctx rctx;
            bool reconfig_result;

            if (wgs->reconfiguring)
                break;
            else
                wgs->reconfiguring = true;

            term_pre_reconfig(wgs->term, wgs->conf);
            rctx.wgs = wgs;
            rctx.hwnd = hwnd;
            rctx.applied = conf_copy(wgs->conf);

            reconfig_result = do_reconfig(
                hwnd, wgs->conf,
                wgs->backend ? backend_cfg_info(wgs->backend) : 0,
                reconfig_apply, &rctx);
            wgs->reconfiguring = false;
            if (!reconfig_result) {
                /* Cancelled: do_reconfig has rolled the settings back
                 * to the ones last applied, which are already live. */
                conf_free(rctx.applied);
                break;
            }

            reconfig_apply(&rctx);
            conf_free(rctx.applied);
            break;
          }
          case IDM_COPYALL:
            term_copyall(wgs->term, clips_system, lenof(clips_system));
            break;
          case IDM_COPY:
            term_request_copy(wgs->term, clips_system, lenof(clips_system));
            break;
          case IDM_PASTE:
            term_request_paste(wgs->term, CLIP_SYSTEM);
            break;
          case IDM_CLRSB:
            term_clrsb(wgs->term);
            break;
          case IDM_RESET:
            term_pwron(wgs->term, true);
            if (wgs->ldisc)
                ldisc_echoedit_update(wgs->ldisc);
            break;
          /*
           * cn: 三个「额外新增」动作，菜单里没有入口，只由功能键触发。
           * 都在 WM_COMMAND/WM_SYSCOMMAND 分发里落地，键盘侧只管投递
           * IDM，逻辑与菜单动作完全共用一条路径。
           */
          case IDM_COPYSESSION: {
            /*
             * 复制会话信息到剪贴板：目标地址（串口模式下是串口线）、
             * 端口、协议名。用 write_aclip（CF_TEXT），与菜单里
             * 「全部复制」走同一套剪贴板所有权管理。
             */
            const char *dest = conf_dest(wgs->conf);
            int protocol = conf_get_int(wgs->conf, CONF_protocol);
            bool serial = protocol == PROT_SERIAL;
            char *text;
            if (serial)
                text = dupprintf("串口：%s", dest ? dest : "");
            else
                text = dupprintf("%s：%d", dest ? dest : "",
                                 conf_get_int(wgs->conf, CONF_port));
            write_aclip(hwnd, CLIP_SYSTEM, text, strlen(text));
            sfree(text);
            cn_toast_notify(wgs, "已复制会话信息");
            break;
          }
          case IDM_SCROLLTOP:
            term_scroll(wgs->term, +1, 0);   /* 回滚区最顶端 */
            break;
          case IDM_SCROLLBOTTOM:
            term_scroll(wgs->term, -1, 0);   /* 回到当前屏幕底部 */
            break;
          case IDM_ABOUT:
            showabout(hwnd);
            break;
          case IDM_HELP:
            launch_help(hwnd, NULL);
            break;
          case SC_MOUSEMENU:
            /*
             * We get this if the System menu has been activated
             * using the mouse.
             */
            show_mouseptr(wgs, true);
            break;
          case SC_KEYMENU:
            /*
             * We get this if the System menu has been activated
             * using the keyboard. This might happen from within
             * TranslateKey, in which case it really wants to be
             * followed by a `space' character to actually _bring
             * the menu up_ rather than just sitting there in
             * `ready to appear' state.
             */
            show_mouseptr(wgs, true);    /* make sure pointer is visible */
            if (lParam == 0)
                PostMessage(hwnd, WM_CHAR, ' ', 0);
            break;
          case IDM_FULLSCREEN:
            flip_full_screen(wgs);
            break;
          default:
            if (wParam >= IDM_SAVED_MIN && wParam < IDM_SAVED_MAX) {
                SendMessage(hwnd, WM_SYSCOMMAND, IDM_SAVEDSESS, wParam);
            }
            if (wParam >= IDM_SPECIAL_MIN && wParam <= IDM_SPECIAL_MAX) {
                int i = (wParam - IDM_SPECIAL_MIN) / 0x10;
                /*
                 * Ensure we haven't been sent a bogus SYSCOMMAND
                 * which would cause us to reference invalid memory
                 * and crash. Perhaps I'm just too paranoid here.
                 */
                if (i >= wgs->n_specials)
                    break;
                if (wgs->backend)
                    backend_special(wgs->backend, wgs->specials[i].code,
                                    wgs->specials[i].arg);
            }
        }
        break;

#define X_POS(l) ((int)(short)LOWORD(l))
#define Y_POS(l) ((int)(short)HIWORD(l))

#define TO_CHR_X(x) ((((x)<0 ? (x)-wgs->font_width+1 :                  \
                       (x))-wgs->offset_width) / wgs->font_width)
#define TO_CHR_Y(y) ((((y)<0 ? (y)-wgs->font_height+1 :                 \
                       (y))-wgs->offset_height) / wgs->font_height)
      case WM_LBUTTONDOWN:
      case WM_MBUTTONDOWN:
      case WM_RBUTTONDOWN:
      case WM_LBUTTONUP:
      case WM_MBUTTONUP:
      case WM_RBUTTONUP:
        if (message == WM_RBUTTONDOWN &&
            ((wParam & MK_CONTROL) ||
             (conf_get_int(wgs->conf, CONF_mouse_is_xterm) == MOUSE_WINDOWS))) {
            POINT cursorpos;

            /* Just in case this happened in mid-select */
            term_cancel_selection_drag(wgs->term);

            show_mouseptr(wgs, true);    /* make sure pointer is visible */
            GetCursorPos(&cursorpos);
            TrackPopupMenu(wgs->popup_menus[CTXMENU].menu,
                           TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON,
                           cursorpos.x, cursorpos.y,
                           0, hwnd, NULL);
            break;
        }
        {
            int button;
            bool press;

            switch (message) {
              case WM_LBUTTONDOWN:
                button = MBT_LEFT;
                wParam |= MK_LBUTTON;
                press = true;
                break;
              case WM_MBUTTONDOWN:
                button = MBT_MIDDLE;
                wParam |= MK_MBUTTON;
                press = true;
                break;
              case WM_RBUTTONDOWN:
                button = MBT_RIGHT;
                wParam |= MK_RBUTTON;
                press = true;
                break;
              case WM_LBUTTONUP:
                button = MBT_LEFT;
                wParam &= ~MK_LBUTTON;
                press = false;
                break;
              case WM_MBUTTONUP:
                button = MBT_MIDDLE;
                wParam &= ~MK_MBUTTON;
                press = false;
                break;
              case WM_RBUTTONUP:
                button = MBT_RIGHT;
                wParam &= ~MK_RBUTTON;
                press = false;
                break;
              default: /* shouldn't happen */
                button = 0;
                press = false;
            }
            show_mouseptr(wgs, true);
            /*
             * Special case: in full-screen mode, if the left
             * button is clicked in the very top left corner of the
             * window, we put up the System menu instead of doing
             * selection.
             */
            {
                bool mouse_on_hotspot = false;
                POINT pt;

                GetCursorPos(&pt);
#ifndef NO_MULTIMON
                if (p_GetMonitorInfoA && p_MonitorFromPoint) {
                    HMONITOR mon;
                    MONITORINFO mi;

                    mon = p_MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);

                    if (mon != NULL) {
                        mi.cbSize = sizeof(MONITORINFO);
                        p_GetMonitorInfoA(mon, &mi);

                        if (mi.rcMonitor.left == pt.x &&
                            mi.rcMonitor.top == pt.y) {
                            mouse_on_hotspot = true;
                        }
                    }
                } else
#endif
                if (pt.x == 0 && pt.y == 0) {
                    mouse_on_hotspot = true;
                }
                if (is_full_screen(wgs) && press &&
                    button == MBT_LEFT && mouse_on_hotspot) {
                    SendMessage(hwnd, WM_SYSCOMMAND, SC_MOUSEMENU,
                                MAKELPARAM(pt.x, pt.y));
                    return 0;
                }
            }

            if (press) {
                click(wgs, button,
                      TO_CHR_X(X_POS(lParam)), TO_CHR_Y(Y_POS(lParam)),
                      wParam & MK_SHIFT, wParam & MK_CONTROL,
                      is_alt_pressed());
                SetCapture(hwnd);
            } else {
                term_mouse(wgs->term, button, translate_button(wgs, button),
                           MA_RELEASE, TO_CHR_X(X_POS(lParam)),
                           TO_CHR_Y(Y_POS(lParam)), wParam & MK_SHIFT,
                           wParam & MK_CONTROL, is_alt_pressed());
                if (!(wParam & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON)))
                    ReleaseCapture();
            }
        }
        return 0;
      case WM_MOUSEMOVE:
        /*
         * Windows seems to like to occasionally send MOUSEMOVE
         * events even if the mouse hasn't moved. Don't unhide
         * the mouse pointer in this case.
         */
        if (wgs->last_mousemove != WM_MOUSEMOVE ||
            wParam != wgs->last_wm_mousemove_wParam ||
            lParam != wgs->last_wm_mousemove_lParam) {
            show_mouseptr(wgs, true);
            wgs->last_mousemove = WM_MOUSEMOVE;
            wgs->last_wm_mousemove_wParam = wParam;
            wgs->last_wm_mousemove_lParam = lParam;
        }
        /*
         * Add the mouse position and message time to the random
         * number noise.
         */
        noise_ultralight(NOISE_SOURCE_MOUSEPOS, lParam);

        if (wParam & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON) &&
            GetCapture() == hwnd) {
            Mouse_Button b;
            if (wParam & MK_LBUTTON)
                b = MBT_LEFT;
            else if (wParam & MK_MBUTTON)
                b = MBT_MIDDLE;
            else
                b = MBT_RIGHT;
            term_mouse(wgs->term, b, translate_button(wgs, b), MA_DRAG,
                       TO_CHR_X(X_POS(lParam)),
                       TO_CHR_Y(Y_POS(lParam)), wParam & MK_SHIFT,
                       wParam & MK_CONTROL, is_alt_pressed());
        } else {
            term_mouse(wgs->term, MBT_NOTHING, MBT_NOTHING, MA_MOVE,
                       TO_CHR_X(X_POS(lParam)),
                       TO_CHR_Y(Y_POS(lParam)), false,
                       false, false);
        }
        return 0;
      case WM_NCMOUSEMOVE:
        if (wgs->last_mousemove != WM_NCMOUSEMOVE ||
            wParam != wgs->last_wm_ncmousemove_wParam ||
            lParam != wgs->last_wm_ncmousemove_lParam) {
            show_mouseptr(wgs, true);
            wgs->last_mousemove = WM_NCMOUSEMOVE;
            wgs->last_wm_ncmousemove_wParam = wParam;
            wgs->last_wm_ncmousemove_lParam = lParam;
        }
        noise_ultralight(NOISE_SOURCE_MOUSEPOS, lParam);
        break;
      case WM_IGNORE_CLIP:
        wgs->ignore_clip = wParam; /* don't panic on DESTROYCLIPBOARD */
        break;
      case WM_DESTROYCLIPBOARD:
        if (!wgs->ignore_clip)
            term_lost_clipboard_ownership(wgs->term, CLIP_SYSTEM);
        wgs->ignore_clip = false;
        return 0;
      case WM_PAINT: {
        PAINTSTRUCT p;

        HideCaret(hwnd);
        hdc = BeginPaint(hwnd, &p);
        if (wgs->pal) {
            SelectPalette(hdc, wgs->pal, true);
            RealizePalette(hdc);
        }

        /*
         * We have to be careful about term_paint(). It will
         * set a bunch of character cells to INVALID and then
         * call do_paint(), which will redraw those cells and
         * _then mark them as done_. This may not be accurate:
         * when painting in WM_PAINT context we are restricted
         * to the rectangle which has just been exposed - so if
         * that only covers _part_ of a character cell and the
         * rest of it was already visible, that remainder will
         * not be redrawn at all. Accordingly, we must not
         * paint any character cell in a WM_PAINT context which
         * already has a pending update due to terminal output.
         * The simplest solution to this - and many, many
         * thanks to Hung-Te Lin for working all this out - is
         * not to do any actual painting at _all_ if there's a
         * pending terminal update: just mark the relevant
         * character cells as INVALID and wait for the
         * scheduled full update to sort it out.
         *
         * I have a suspicion this isn't the _right_ solution.
         * An alternative approach would be to have terminal.c
         * separately track what _should_ be on the terminal
         * screen and what _is_ on the terminal screen, and
         * have two completely different types of redraw (one
         * for full updates, which syncs the former with the
         * terminal itself, and one for WM_PAINT which syncs
         * the latter with the former); yet another possibility
         * would be to have the Windows front end do what the
         * GTK one already does, and maintain a bitmap of the
         * current terminal appearance so that WM_PAINT becomes
         * completely trivial. However, this should do for now.
         */
        assert(!wgs->wintw_hdc);
        wgs->wintw_hdc = hdc;
        term_paint(wgs->term,
                   (p.rcPaint.left-wgs->offset_width)/wgs->font_width,
                   (p.rcPaint.top-wgs->offset_height)/wgs->font_height,
                   (p.rcPaint.right-wgs->offset_width-1)/wgs->font_width,
                   (p.rcPaint.bottom-wgs->offset_height-1)/wgs->font_height,
                   !wgs->term->window_update_pending);
        wgs->wintw_hdc = NULL;

        if (p.fErase ||
            p.rcPaint.left  < wgs->offset_width  ||
            p.rcPaint.top   < wgs->offset_height ||
            p.rcPaint.right >= (wgs->offset_width +
                                wgs->font_width*wgs->term->cols) ||
            p.rcPaint.bottom>= (wgs->offset_height +
                                wgs->font_height*wgs->term->rows)) {
            HBRUSH fillcolour, oldbrush;
            HPEN   edge, oldpen;
            fillcolour = CreateSolidBrush (
                wgs->colours[ATTR_DEFBG>>ATTR_BGSHIFT]);
            oldbrush = SelectObject(hdc, fillcolour);
            edge = CreatePen(PS_SOLID, 0,
                             wgs->colours[ATTR_DEFBG>>ATTR_BGSHIFT]);
            oldpen = SelectObject(hdc, edge);

            /*
             * Jordan Russell reports that this apparently
             * ineffectual IntersectClipRect() call masks a
             * Windows NT/2K bug causing strange display
             * problems when the PuTTY window is taller than
             * the primary monitor. It seems harmless enough...
             */
            IntersectClipRect(hdc,
                              p.rcPaint.left, p.rcPaint.top,
                              p.rcPaint.right, p.rcPaint.bottom);

            ExcludeClipRect(
                hdc, wgs->offset_width, wgs->offset_height,
                wgs->offset_width+wgs->font_width*wgs->term->cols,
                wgs->offset_height+wgs->font_height*wgs->term->rows);

            Rectangle(hdc, p.rcPaint.left, p.rcPaint.top,
                      p.rcPaint.right, p.rcPaint.bottom);

            /* SelectClipRgn(hdc, NULL); */

            SelectObject(hdc, oldbrush);
            DeleteObject(fillcolour);
            SelectObject(hdc, oldpen);
            DeleteObject(edge);
        }
        SelectObject(hdc, GetStockObject(SYSTEM_FONT));
        SelectObject(hdc, GetStockObject(WHITE_PEN));
        EndPaint(hwnd, &p);
        ShowCaret(hwnd);
        return 0;
      }
      case WM_NETEVENT:
      case WM_DONE_WITH_SOCKET:
        winselgui_response(message, wParam, lParam);
        return 0;
      case WM_SETFOCUS:
        /*
         * Keep the terminal in plain-ASCII input mode: detach this
         * window's IME context so no Chinese (or other IME) input can
         * be composed into the session. Other programs are unaffected,
         * and the context is restored in WM_DESTROY.
         */
        if (wgs) {
            if (!wgs->imc)
                wgs->imc = ImmAssociateContext(hwnd, NULL);
            else
                ImmAssociateContext(hwnd, NULL);
        }
        term_set_focus(wgs->term, true);
        CreateCaret(hwnd, wgs->caretbm, wgs->font_width, wgs->font_height);
        ShowCaret(hwnd);
        flash_window(wgs, 0);               /* stop */
        wgs->compose_state = 0;
        term_update(wgs->term);
        break;
      case WM_KILLFOCUS:
        show_mouseptr(wgs, true);
        term_set_focus(wgs->term, false);
        DestroyCaret();
        wgs->caret_x = wgs->caret_y = -1; /* ensure caret replaced next time */
        term_update(wgs->term);
        break;
      case WM_ENTERSIZEMOVE:
        EnableSizeTip(true);
        wgs->resizing = true;
        wgs->need_backend_resize = false;
        /*
         * 兜底：若上一次拖动的 WM_EXITSIZEMOVE 因故没跑到（例如 modal
         * 循环被打断、窗口被禁用后重入），开关会留在打开状态。这里
         * 发现遗留标记就顺手清掉，避免状态一路带下去。
         */
        if (!wgs->outline_resize && outline_marker_present()) {
            BOOL drag_full = TRUE;
            if (SystemParametersInfo(SPI_GETDRAGFULLWINDOWS, 0,
                                     &drag_full, 0) && drag_full)
                SystemParametersInfo(SPI_SETDRAGFULLWINDOWS, 0, NULL,
                                     SPIF_SENDCHANGE);
            outline_set_marker(false);
        }
        /*
         * Reflow live during the drag, but hold back the back-end
         * resize notification: only the size the user settles on is
         * worth telling the server about.
         */
        term_set_defer_backend_size(wgs->term, true);
        break;
      case WM_EXITSIZEMOVE:
        EnableSizeTip(false);
        wgs->resizing = false;
        /*
         * 拖动期间临时打开过「拖动时显示窗口内容」，这里恢复成用户原本的
         * 设置（关闭）。同样只带 SPIF_SENDCHANGE，不动注册表。
         */
        if (wgs->outline_resize) {
            wgs->outline_resize = false;
            SystemParametersInfo(SPI_SETDRAGFULLWINDOWS, 0, NULL,
                                 SPIF_SENDCHANGE);
            outline_set_marker(false);
        }
        term_set_defer_backend_size(wgs->term, false);
        if (wgs->need_backend_resize) {
            term_size(wgs->term, conf_get_int(wgs->conf, CONF_height),
                      conf_get_int(wgs->conf, CONF_width),
                      conf_get_int(wgs->conf, CONF_savelines));
            InvalidateRect(hwnd, NULL, true);
        }
        recompute_window_offset(wgs);
        break;
      case WM_SIZING:
        /*
         * This does two jobs:
         * 1) Keep the sizetip uptodate
         * 2) Make sure the window size is _stepped_ in units of the font size.
         */
        resize_action = conf_get_int(wgs->conf, CONF_resize_action);
        if (resize_action == RESIZE_TERM ||
            (resize_action == RESIZE_EITHER && !is_alt_pressed())) {
            int width, height, w, h, ew, eh;
            LPRECT r = (LPRECT) lParam;

            if (!wgs->need_backend_resize && resize_action == RESIZE_EITHER &&
                (conf_get_int(wgs->conf, CONF_height) != wgs->term->rows ||
                 conf_get_int(wgs->conf, CONF_width) != wgs->term->cols)) {
                /*
                 * Great! It seems that both the terminal size and the
                 * font size have been changed and the user is now dragging.
                 *
                 * It will now be difficult to get back to the configured
                 * font size!
                 *
                 * This would be easier but it seems to be too confusing.
                 */
                conf_set_int(wgs->conf, CONF_height, wgs->term->rows);
                conf_set_int(wgs->conf, CONF_width, wgs->term->cols);

                InvalidateRect(hwnd, NULL, true);
                wgs->need_backend_resize = true;
            }

            width = r->right - r->left - wgs->extra_width;
            height = r->bottom - r->top - wgs->extra_height;
            w = (width + wgs->font_width / 2) / wgs->font_width;
            if (w < 1)
                w = 1;
            h = (height + wgs->font_height / 2) / wgs->font_height;
            if (h < 1)
                h = 1;
            UpdateSizeTip(hwnd, w, h);
            ew = width - w * wgs->font_width;
            eh = height - h * wgs->font_height;
            if (ew != 0) {
                if (wParam == WMSZ_LEFT ||
                    wParam == WMSZ_BOTTOMLEFT || wParam == WMSZ_TOPLEFT)
                    r->left += ew;
                else
                    r->right -= ew;
            }
            if (eh != 0) {
                if (wParam == WMSZ_TOP ||
                    wParam == WMSZ_TOPRIGHT || wParam == WMSZ_TOPLEFT)
                    r->top += eh;
                else
                    r->bottom -= eh;
            }
            if (ew || eh)
                return 1;
            else
                return 0;
        } else {
            int width, height, w, h, rv = 0;
            int window_border = conf_get_int(wgs->conf, CONF_window_border);
            int ex_width = wgs->extra_width +
                (window_border - wgs->offset_width) * 2;
            int ex_height = wgs->extra_height +
                (window_border - wgs->offset_height) * 2;
            LPRECT r = (LPRECT) lParam;

            width = r->right - r->left - ex_width;
            height = r->bottom - r->top - ex_height;

            w = (width + wgs->term->cols/2)/wgs->term->cols;
            h = (height + wgs->term->rows/2)/wgs->term->rows;
            if ( r->right != r->left + w*wgs->term->cols + ex_width)
                rv = 1;

            if (wParam == WMSZ_LEFT ||
                wParam == WMSZ_BOTTOMLEFT || wParam == WMSZ_TOPLEFT)
                r->left = r->right - w*wgs->term->cols - ex_width;
            else
                r->right = r->left + w*wgs->term->cols + ex_width;

            if (r->bottom != r->top + h*wgs->term->rows + ex_height)
                rv = 1;

            if (wParam == WMSZ_TOP ||
                wParam == WMSZ_TOPRIGHT || wParam == WMSZ_TOPLEFT)
                r->top = r->bottom - h*wgs->term->rows - ex_height;
            else
                r->bottom = r->top + h*wgs->term->rows + ex_height;

            return rv;
        }
        /* break;  (never reached) */
      case WM_FULLSCR_ON_MAX:
        wgs->fullscr_on_max = true;
        break;
      case WM_MOVE:
        term_notify_window_pos(wgs->term, LOWORD(lParam), HIWORD(lParam));
        sys_cursor_update(wgs);
        break;
      case WM_SIZE:
        /*
         * cn: 覆盖层跟着终端客户区走。放在最前面，是因为下面全屏
         * 相关分支有几处提前 return 0，挂太靠后会漏掉这些尺寸变化。
         */
        cn_dim_sync_size(wgs);
        resize_action = conf_get_int(wgs->conf, CONF_resize_action);
        term_notify_minimised(wgs->term, wParam == SIZE_MINIMIZED);
        {
            /*
             * WM_SIZE's lParam tells us the size of the client area.
             * But historic PuTTY practice is that we want to tell the
             * terminal the size of the overall window.
             */
            RECT r;
            GetWindowRect(hwnd, &r);
            term_notify_window_size_pixels(
                wgs->term, r.right - r.left, r.bottom - r.top);
        }
        if (wParam == SIZE_MINIMIZED)
            sw_SetWindowText(hwnd,
                             conf_get_bool(wgs->conf, CONF_win_name_always) ?
                             wgs->window_name : wgs->icon_name);
        if (wParam == SIZE_RESTORED || wParam == SIZE_MAXIMIZED)
            sw_SetWindowText(hwnd, wgs->window_name);
        if (wParam == SIZE_RESTORED) {
            wgs->processed_resize = false;
            clear_full_screen(wgs);
            if (wgs->processed_resize) {
                /*
                 * Inhibit normal processing of this WM_SIZE; a
                 * secondary one was triggered just now by
                 * clear_full_screen which contained the correct
                 * client area size.
                 */
                return 0;
            }
        }
        if (wParam == SIZE_MAXIMIZED && wgs->fullscr_on_max) {
            wgs->fullscr_on_max = false;
            wgs->processed_resize = false;
            make_full_screen(wgs);
            if (wgs->processed_resize) {
                /*
                 * Inhibit normal processing of this WM_SIZE; a
                 * secondary one was triggered just now by
                 * make_full_screen which contained the correct client
                 * area size.
                 */
                return 0;
            }
        }

        wgs->processed_resize = true;

        if (resize_action == RESIZE_DISABLED) {
            /* A resize, well it better be a minimize. */
            reset_window(wgs, -1);
        } else {
            if (wParam == SIZE_MAXIMIZED) {
                wgs->was_zoomed = true;
                wgs->prev_rows = wgs->term->rows;
                wgs->prev_cols = wgs->term->cols;
                if (resize_action == RESIZE_TERM)
                    wm_size_resize_term(wgs, lParam);
                reset_window(wgs, 0);
            } else if (wParam == SIZE_RESTORED && wgs->was_zoomed) {
                wgs->was_zoomed = false;
                if (resize_action == RESIZE_TERM) {
                    wm_size_resize_term(wgs, lParam);
                    reset_window(wgs, 2);
                } else if (resize_action != RESIZE_FONT)
                    reset_window(wgs, 2);
                else
                    reset_window(wgs, 0);
            } else if (wParam == SIZE_MINIMIZED) {
                /* do nothing */
            } else if (resize_action == RESIZE_TERM ||
                       (resize_action == RESIZE_EITHER &&
                        !is_alt_pressed())) {
                wm_size_resize_term(wgs, lParam);

                /*
                 * Sometimes, we can get a spontaneous resize event
                 * outside a WM_SIZING interactive drag which wants to
                 * set us to a new specific SIZE_RESTORED size. An
                 * example is what happens if you press Windows+Right
                 * and then Windows+Up: the first operation fits the
                 * window to the right-hand half of the screen, and
                 * the second one changes that for the top right
                 * quadrant. In that situation, if we've responded
                 * here by resizing the terminal, we may still need to
                 * recompute the border around the window and do a
                 * full redraw to clear the new border.
                 */
                if (!wgs->resizing)
                    recompute_window_offset(wgs);
            } else {
                reset_window(wgs, 0);
            }
        }
        sys_cursor_update(wgs);
        return 0;
      case WM_DPICHANGED:
        wgs->dpi_info.cur_dpi.x = LOWORD(wParam);
        wgs->dpi_info.cur_dpi.y = HIWORD(wParam);
        wgs->dpi_info.new_wnd_rect = *(RECT*)(lParam);
        reset_window(wgs, 3);
        return 0;
      case WM_VSCROLL:
        switch (LOWORD(wParam)) {
          case SB_BOTTOM:
            term_scroll(wgs->term, -1, 0);
            break;
          case SB_TOP:
            term_scroll(wgs->term, +1, 0);
            break;
          case SB_LINEDOWN:
            term_scroll(wgs->term, 0, +1);
            break;
          case SB_LINEUP:
            term_scroll(wgs->term, 0, -1);
            break;
          case SB_PAGEDOWN:
            term_scroll(wgs->term, 0, +wgs->term->rows / 2);
            break;
          case SB_PAGEUP:
            term_scroll(wgs->term, 0, -wgs->term->rows / 2);
            break;
          case SB_THUMBPOSITION:
          case SB_THUMBTRACK: {
            /*
             * Use GetScrollInfo instead of HIWORD(wParam) to get
             * 32-bit scroll position.
             */
            SCROLLINFO si;

            si.cbSize = sizeof(si);
            si.fMask = SIF_TRACKPOS;
            if (GetScrollInfo(hwnd, SB_VERT, &si) == 0)
                si.nTrackPos = HIWORD(wParam);
            term_scroll(wgs->term, 1, si.nTrackPos);
            break;
          }
        }

        if (wgs->in_scrollbar_loop) {
            /*
             * Allow window updates to happen during interactive
             * scroll.
             *
             * When the user takes hold of our window's scrollbar and
             * wobbles it interactively back and forth, or presses on
             * one of the arrow buttons at the ends, the first thing
             * that happens is that this window procedure receives
             * WM_SYSCOMMAND / SC_VSCROLL. [1] The default handler for
             * that window message starts a subsidiary message loop,
             * which continues to run until the user lets go of the
             * scrollbar again. All WM_VSCROLL / SB_THUMBTRACK
             * messages are generated by the handlers within that
             * subsidiary message loop.
             *
             * So, during that time, _our_ message loop is not
             * running, which means toplevel callbacks and timers and
             * so forth are not happening, which means that when we
             * redraw the window and set a timer to clear the cooldown
             * flag 20ms later, that timer never fires, and we aren't
             * able to keep redrawing the window.
             *
             * The 'obvious' answer would be to seize that SYSCOMMAND
             * ourselves and inhibit the default handler, so that our
             * message loop carries on running. But that would mean
             * we'd have to reimplement the whole of the scrollbar
             * handler!
             *
             * So instead we apply a bodge: set a static variable that
             * indicates that we're _in_ that sub-loop, and if so,
             * decide it's OK to manually call term_update() proper,
             * bypassing the timer and cooldown and rate-limiting
             * systems completely, whenever we see an SB_THUMBTRACK.
             * This shouldn't cause a rate overload, because we're
             * only doing it once per UI event!
             *
             * [1] Actually, there's an extra oddity where SC_HSCROLL
             * and SC_VSCROLL have their documented values the wrong
             * way round. Many people on the Internet have noticed
             * this, e.g. https://stackoverflow.com/q/55528397
             */
            term_update(wgs->term);
        }
        break;
      case WM_PALETTECHANGED:
        if ((HWND) wParam != hwnd && wgs->pal != NULL) {
            HDC hdc = make_hdc(wgs);
            if (hdc) {
                if (RealizePalette(hdc) > 0)
                    UpdateColors(hdc);
                free_hdc(wgs, hdc);
            }
        }
        break;
      case WM_QUERYNEWPALETTE:
        if (wgs->pal != NULL) {
            HDC hdc = make_hdc(wgs);
            if (hdc) {
                if (RealizePalette(hdc) > 0)
                    UpdateColors(hdc);
                free_hdc(wgs, hdc);
                return true;
            }
        }
        return false;
      case WM_KEYDOWN:
      case WM_SYSKEYDOWN:
      case WM_KEYUP:
      case WM_SYSKEYUP:
        /*
         * Add the scan code and keypress timing to the random
         * number noise.
         */
        noise_ultralight(NOISE_SOURCE_KEY, lParam);

        /*
         * cn: F1-F12 本地快捷键优先分发。纯 F 键（含 Ctrl/Shift 组合）
         * 命中绑定表就直接返回，不让 TranslateKey 把它转成终端序列；
         * Alt+F 一律放行，由 TranslateKey 生成远程功能键序列。
         */
        if (cn_try_local_fkey(wgs, message, wParam, lParam))
            return 0;

        /*
         * We don't do TranslateMessage since it disassociates the
         * resulting CHAR message from the KEYDOWN that sparked it,
         * which we occasionally don't want. Instead, we process
         * KEYDOWN, and call the Win32 translator functions so that
         * we get the translations under _our_ control.
         */
        {
            unsigned char buf[20];
            int len;

            if (wParam == VK_PROCESSKEY || /* IME PROCESS key */
                wParam == VK_PACKET) {     /* 'this key is a Unicode char' */
                if (message == WM_KEYDOWN) {
                    MSG m;
                    m.hwnd = hwnd;
                    m.message = WM_KEYDOWN;
                    m.wParam = wParam;
                    m.lParam = lParam & 0xdfff;
                    TranslateMessage(&m);
                } else break; /* pass to Windows for default processing */
            } else {
                len = TranslateKey(wgs, message, wParam, lParam, buf);
                if (len == -1)
                    return sw_DefWindowProc(hwnd, message, wParam, lParam);

                if (len != 0) {
                    /*
                     * We need not bother about stdin backlogs
                     * here, because in GUI PuTTY we can't do
                     * anything about it anyway; there's no means
                     * of asking Windows to hold off on KEYDOWN
                     * messages. We _have_ to buffer everything
                     * we're sent.
                     */
                    term_keyinput(wgs->term, -1, buf, len);
                    show_mouseptr(wgs, false);
                }
            }
        }
        return 0;
      case WM_INPUTLANGCHANGE:
        /* wParam == Font number */
        /* lParam == Locale */
        set_input_locale(wgs, (HKL)lParam);
        sys_cursor_update(wgs);
        break;
      case WM_IME_STARTCOMPOSITION: {
        HIMC hImc = ImmGetContext(hwnd);
        ImmSetCompositionFont(hImc, &wgs->lfont);
        ImmReleaseContext(hwnd, hImc);
        break;
      }
      case WM_IME_COMPOSITION: {
        HIMC hIMC;
        int n;
        char *buff;

        if (osPlatformId == VER_PLATFORM_WIN32_WINDOWS ||
            osPlatformId == VER_PLATFORM_WIN32s)
            break; /* no Unicode */

        if ((lParam & GCS_RESULTSTR) == 0) /* Composition unfinished. */
            break; /* fall back to DefWindowProc */

        hIMC = ImmGetContext(hwnd);
        n = ImmGetCompositionStringW(hIMC, GCS_RESULTSTR, NULL, 0);

        if (n > 0) {
            int i;
            buff = snewn(n, char);
            ImmGetCompositionStringW(hIMC, GCS_RESULTSTR, buff, n);
            /*
             * Jaeyoun Chung reports that Korean character
             * input doesn't work correctly if we do a single
             * term_keyinputw covering the whole of buff. So
             * instead we send the characters one by one.
             */
            /* don't divide SURROGATE PAIR */
            if (wgs->ldisc) {
                for (i = 0; i < n; i += 2) {
                    WCHAR hs = *(unsigned short *)(buff+i);
                    if (IS_HIGH_SURROGATE(hs) && i+2 < n) {
                        WCHAR ls = *(unsigned short *)(buff+i+2);
                        if (IS_LOW_SURROGATE(ls)) {
                            term_keyinputw(
                                wgs->term, (unsigned short *)(buff+i), 2);
                            i += 2;
                            continue;
                        }
                    }
                    term_keyinputw(
                        wgs->term, (unsigned short *)(buff+i), 1);
                }
            }
            free(buff);
        }
        ImmReleaseContext(hwnd, hIMC);
        return 1;
      }

      case WM_IME_CHAR:
        if (wParam & 0xFF00) {
            char buf[2];

            buf[1] = wParam;
            buf[0] = wParam >> 8;
            term_keyinput(wgs->term, wgs->kbd_codepage, buf, 2);
        } else {
            char c = (unsigned char) wParam;
            term_seen_key_event(wgs->term);
            term_keyinput(wgs->term, wgs->kbd_codepage, &c, 1);
        }
        return (0);
      case WM_CHAR:
      case WM_SYSCHAR:
        /*
         * Nevertheless, we are prepared to deal with WM_CHAR
         * messages, should they crop up. So if someone wants to
         * post the things to us as part of a macro manoeuvre,
         * we're ready to cope.
         */
        if (unicode_window) {
            wchar_t c = wParam;

            if (IS_HIGH_SURROGATE(c)) {
                wgs->pending_surrogate = c;
            } else if (IS_SURROGATE_PAIR(wgs->pending_surrogate, c)) {
                wchar_t pair[2];
                pair[0] = wgs->pending_surrogate;
                pair[1] = c;
                term_keyinputw(wgs->term, pair, 2);
            } else if (!IS_SURROGATE(c)) {
                term_keyinputw(wgs->term, &c, 1);
            }
        } else {
            char c = (unsigned char)wParam;
            term_seen_key_event(wgs->term);
            if (wgs->ldisc)
                term_keyinput(wgs->term, CP_ACP, &c, 1);
        }
        return 0;
      case WM_SYSCOLORCHANGE:
        if (conf_get_bool(wgs->conf, CONF_system_colour)) {
            /* Refresh palette from system colours. */
            term_notify_palette_changed(wgs->term);
            init_palette(wgs);
            /* Force a repaint of the terminal window. */
            term_invalidate(wgs->term);
        }
        break;
      case WM_GOT_CLIPDATA:
        process_clipdata(wgs, (HGLOBAL)lParam, wParam);
        return 0;
      default:
        if (message == wm_mousewheel || message == WM_MOUSEWHEEL
                                                || message == WM_MOUSEHWHEEL) {
            bool shift_pressed = false, control_pressed = false;

            if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
                wgs->wheel_accumulator += (short)HIWORD(wParam);
                shift_pressed=LOWORD(wParam) & MK_SHIFT;
                control_pressed=LOWORD(wParam) & MK_CONTROL;
            } else {
                BYTE keys[256];
                wgs->wheel_accumulator += (int)wParam;
                if (GetKeyboardState(keys)!=0) {
                    shift_pressed=keys[VK_SHIFT]&0x80;
                    control_pressed=keys[VK_CONTROL]&0x80;
                }
            }

            /* process events when the threshold is reached */
            while (abs(wgs->wheel_accumulator) >= WHEEL_DELTA) {
                int b;

                /* reduce amount for next time */
                if (wgs->wheel_accumulator > 0) {
                    b = message == WM_MOUSEHWHEEL ? MBT_WHEEL_RIGHT : MBT_WHEEL_UP;
                    wgs->wheel_accumulator -= WHEEL_DELTA;
                } else if (wgs->wheel_accumulator < 0) {
                    b =  message == WM_MOUSEHWHEEL ? MBT_WHEEL_LEFT : MBT_WHEEL_DOWN;
                    wgs->wheel_accumulator += WHEEL_DELTA;
                } else
                    break;

                if (wgs->send_raw_mouse &&
                    !(conf_get_bool(wgs->conf, CONF_mouse_override) &&
                      shift_pressed)) {
                    /* Mouse wheel position is in screen coordinates for
                     * some reason */
                    POINT p;
                    p.x = X_POS(lParam); p.y = Y_POS(lParam);
                    if (ScreenToClient(hwnd, &p)) {
                        /* send a mouse-down followed by a mouse up */
                        term_mouse(wgs->term, b, translate_button(wgs, b),
                                   MA_CLICK,
                                   TO_CHR_X(p.x),
                                   TO_CHR_Y(p.y), shift_pressed,
                                   control_pressed, is_alt_pressed());
                    } /* else: not sure when this can fail */
                } else if (message != WM_MOUSEHWHEEL) {
                    /* trigger a scroll */
                    term_scroll(wgs->term, 0,
                                b == MBT_WHEEL_UP ?
                                -wgs->term->rows / 2 : wgs->term->rows / 2);
                }
            }
            return 0;
        }
    }

    /*
     * Any messages we don't process completely above are passed through to
     * DefWindowProc() for default processing.
     */
    return sw_DefWindowProc(hwnd, message, wParam, lParam);
}

/*
 * Move the system caret. (We maintain one, even though it's
 * invisible, for the benefit of blind people: apparently some
 * helper software tracks the system caret, so we should arrange to
 * have one.)
 */
static void wintw_set_cursor_pos(TermWin *tw, int x, int y)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    int cx, cy;

    if (!wgs->term->has_focus) return;

    /*
     * Avoid gratuitously re-updating the cursor position and IMM
     * window if there's no actual change required.
     */
    cx = x * wgs->font_width + wgs->offset_width;
    cy = y * wgs->font_height + wgs->offset_height;
    if (cx == wgs->caret_x && cy == wgs->caret_y)
        return;
    wgs->caret_x = cx;
    wgs->caret_y = cy;

    sys_cursor_update(wgs);
}

static void sys_cursor_update(WinGuiSeat *wgs)
{
    COMPOSITIONFORM cf;
    HIMC hIMC;

    if (!wgs->term->has_focus) return;

    if (wgs->caret_x < 0 || wgs->caret_y < 0)
        return;

    SetCaretPos(wgs->caret_x, wgs->caret_y);

    /* IMM calls on Win98 and beyond only */
    if (osPlatformId == VER_PLATFORM_WIN32s) return; /* 3.11 */

    if (osPlatformId == VER_PLATFORM_WIN32_WINDOWS &&
        osMinorVersion == 0) return; /* 95 */

    /* we should have the IMM functions */
    hIMC = ImmGetContext(wgs->term_hwnd);
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos.x = wgs->caret_x;
    cf.ptCurrentPos.y = wgs->caret_y;
    ImmSetCompositionWindow(hIMC, &cf);

    ImmReleaseContext(wgs->term_hwnd, hIMC);
}

static void draw_horizontal_line_on_text(
    WinGuiSeat *wgs, int y, int lattr, RECT line_box, COLORREF colour)
{
    if (lattr == LATTR_TOP || lattr == LATTR_BOT) {
        y *= 2;
        if (lattr == LATTR_BOT)
            y -= wgs->font_height;
    }

    if (!(0 <= y && y < wgs->font_height))
        return;

    HPEN oldpen = SelectObject(wgs->wintw_hdc, CreatePen(PS_SOLID, 0, colour));
    MoveToEx(wgs->wintw_hdc, line_box.left, line_box.top + y, NULL);
    LineTo(wgs->wintw_hdc, line_box.right, line_box.top + y);
    oldpen = SelectObject(wgs->wintw_hdc, oldpen);
    DeleteObject(oldpen);
}

/*
 * Draw a line of text in the window, at given character
 * coordinates, in given attributes.
 *
 * We are allowed to fiddle with the contents of `text'.
 */
static void do_text_internal(
    WinGuiSeat *wgs, int x, int y, wchar_t *text, int len,
    unsigned long attr, int lattr, truecolour truecolour)
{
    COLORREF fg, bg, t;
    int nfg, nbg, nfont;
    RECT line_box;
    bool force_manual_underline = false;
    int fnt_width, char_width;
    int text_adjust = 0;
    int xoffset = 0;
    int maxlen, remaining;
    bool opaque;
    bool is_cursor = false;
    int *lpDx = NULL;
    size_t lpDx_len = 0;
    bool use_lpDx;
    wchar_t *wbuf = NULL;
    char *cbuf = NULL;
    size_t wbuflen = 0, cbuflen = 0;
    int len2; /* for SURROGATE PAIR */

    lattr &= LATTR_MODE;

    char_width = fnt_width = wgs->font_width * (1 + (lattr != LATTR_NORM));

    if (attr & ATTR_WIDE)
        char_width *= 2;

    /* Only want the left half of double width lines */
    if (lattr != LATTR_NORM && x*2 >= wgs->term->cols)
        return;

    x *= fnt_width;
    y *= wgs->font_height;
    x += wgs->offset_width;
    y += wgs->offset_height;

    if ((attr & ATTR_ACTCURS) &&
        (wgs->cursor_type == CURSOR_BLOCK || wgs->term->big_cursor)) {
        truecolour.fg = truecolour.bg = optionalrgb_none;
        attr &= ~(ATTR_REVERSE|ATTR_BLINK|ATTR_COLOURS|ATTR_DIM);
        /* cursor fg and bg */
        attr |= (260 << ATTR_FGSHIFT) | (261 << ATTR_BGSHIFT);
        is_cursor = true;
    }

    nfont = 0;
    if (wgs->vtmode == VT_POORMAN && lattr != LATTR_NORM) {
        /* Assume a poorman font is borken in other ways too. */
        lattr = LATTR_WIDE;
    } else
        switch (lattr) {
          case LATTR_NORM:
            break;
          case LATTR_WIDE:
            nfont |= FONT_WIDE;
            break;
          default:
            nfont |= FONT_WIDE + FONT_HIGH;
            break;
        }
    if (attr & ATTR_NARROW)
        nfont |= FONT_NARROW;

#ifdef USES_VTLINE_HACK
    /* Special hack for the VT100 linedraw glyphs. */
    if (text[0] >= 0x23BA && text[0] <= 0x23BD) {
        switch ((unsigned char) (text[0])) {
          case 0xBA:
            text_adjust = -2 * wgs->font_height / 5;
            break;
          case 0xBB:
            text_adjust = -1 * wgs->font_height / 5;
            break;
          case 0xBC:
            text_adjust = wgs->font_height / 5;
            break;
          case 0xBD:
            text_adjust = 2 * wgs->font_height / 5;
            break;
        }
        if (lattr == LATTR_TOP || lattr == LATTR_BOT)
            text_adjust *= 2;
        text[0] = wgs->ucsdata.unitab_xterm['q'];
        if (attr & ATTR_UNDER) {
            attr &= ~ATTR_UNDER;
            force_manual_underline = true;
        }
    }
#endif

    /* Anything left as an original character set is unprintable. */
    if (DIRECT_CHAR(text[0]) &&
        (len < 2 || !IS_SURROGATE_PAIR(text[0], text[1]))) {
        int i;
        for (i = 0; i < len; i++)
            text[i] = 0xFFFD;
    }

    /* OEM CP */
    if ((text[0] & CSET_MASK) == CSET_OEMCP)
        nfont |= FONT_OEM;

    nfg = ((attr & ATTR_FGMASK) >> ATTR_FGSHIFT);
    nbg = ((attr & ATTR_BGMASK) >> ATTR_BGSHIFT);
    if (wgs->bold_font_mode == BOLD_FONT && (attr & ATTR_BOLD))
        nfont |= FONT_BOLD;
    if (wgs->und_mode == UND_FONT && (attr & ATTR_UNDER))
        nfont |= FONT_UNDERLINE;
    another_font(wgs, nfont);
    if (!wgs->fonts[nfont]) {
        if (nfont & FONT_UNDERLINE)
            force_manual_underline = true;
        /* Don't do the same for manual bold, it could be bad news. */

        nfont &= ~(FONT_BOLD | FONT_UNDERLINE);
    }
    another_font(wgs, nfont);
    if (!wgs->fonts[nfont])
        nfont = FONT_NORMAL;
    if (attr & ATTR_REVERSE) {
        struct optionalrgb trgb;

        t = nfg;
        nfg = nbg;
        nbg = t;

        trgb = truecolour.fg;
        truecolour.fg = truecolour.bg;
        truecolour.bg = trgb;
    }
    if (wgs->bold_colours && (attr & ATTR_BOLD) && !is_cursor) {
        if (nfg < 16) nfg |= 8;
        else if (nfg >= 256) nfg |= 1;
    }
    if (wgs->bold_colours && (attr & ATTR_BLINK)) {
        if (nbg < 16) nbg |= 8;
        else if (nbg >= 256) nbg |= 1;
    }
    if (!wgs->pal && truecolour.fg.enabled)
        fg = RGB(truecolour.fg.r, truecolour.fg.g, truecolour.fg.b);
    else
        fg = wgs->colours[nfg];

    if (!wgs->pal && truecolour.bg.enabled)
        bg = RGB(truecolour.bg.r, truecolour.bg.g, truecolour.bg.b);
    else
        bg = wgs->colours[nbg];

    if (!wgs->pal && (attr & ATTR_DIM)) {
        fg = RGB(GetRValue(fg) * 2 / 3,
                 GetGValue(fg) * 2 / 3,
                 GetBValue(fg) * 2 / 3);
    }

    SelectObject(wgs->wintw_hdc, wgs->fonts[nfont]);
    SetTextColor(wgs->wintw_hdc, fg);
    SetBkColor(wgs->wintw_hdc, bg);
    if (attr & TATTR_COMBINING)
        SetBkMode(wgs->wintw_hdc, TRANSPARENT);
    else
        SetBkMode(wgs->wintw_hdc, OPAQUE);
    line_box.left = x;
    line_box.top = y;
    line_box.right = x + char_width * len;
    line_box.bottom = y + wgs->font_height;
    /* adjust line_box.right for SURROGATE PAIR & VARIATION SELECTOR */
    {
        int i;
        int rc_width = 0;
        for (i = 0; i < len ; i++) {
            if (i+1 < len && IS_HIGH_VARSEL(text[i], text[i+1])) {
                i++;
            } else if (i+1 < len && IS_SURROGATE_PAIR(text[i], text[i+1])) {
                rc_width += char_width;
                i++;
            } else if (IS_LOW_VARSEL(text[i])) {
                /* do nothing */
            } else {
                rc_width += char_width;
            }
        }
        line_box.right = line_box.left + rc_width;
    }

    /* Only want the left half of double width lines */
    if (line_box.right > wgs->font_width*wgs->term->cols+wgs->offset_width)
        line_box.right = wgs->font_width*wgs->term->cols+wgs->offset_width;

    if (wgs->font_varpitch) {
        /*
         * If we're using a variable-pitch font, we unconditionally
         * draw the glyphs one at a time and centre them in their
         * character cells (which means in particular that we must
         * disable the lpDx mechanism). This gives slightly odd but
         * generally reasonable results.
         */
        xoffset = char_width / 2;
        SetTextAlign(wgs->wintw_hdc, TA_TOP | TA_CENTER | TA_NOUPDATECP);
        use_lpDx = false;
        maxlen = 1;
    } else {
        /*
         * In a fixed-pitch font, we draw the whole string in one go
         * in the normal way.
         */
        xoffset = 0;
        SetTextAlign(wgs->wintw_hdc, TA_TOP | TA_LEFT | TA_NOUPDATECP);
        use_lpDx = true;
        maxlen = len;
    }

    opaque = true;                     /* start by erasing the rectangle */
    for (remaining = len; remaining > 0;
         text += len, remaining -= len, x += char_width * len2) {
        len = (maxlen < remaining ? maxlen : remaining);
        /* don't divide SURROGATE PAIR and VARIATION SELECTOR */
        len2 = len;
        if (maxlen == 1) {
            if (remaining >= 1 && IS_SURROGATE_PAIR(text[0], text[1]))
                len++;
            if (remaining-len >= 1 && IS_LOW_VARSEL(text[len]))
                len++;
            else if (remaining-len >= 2 &&
                     IS_HIGH_VARSEL(text[len], text[len+1]))
                len += 2;
        }

        if (len > lpDx_len)
            sgrowarray(lpDx, lpDx_len, len);

        {
            int i;
            /* only last char has dx width in SURROGATE PAIR and
             * VARIATION sequence */
            for (i = 0; i < len; i++) {
                lpDx[i] = char_width;
                if (i+1 < len && IS_HIGH_VARSEL(text[i], text[i+1])) {
                    if (i > 0) lpDx[i-1] = 0;
                    lpDx[i] = 0;
                    i++;
                    lpDx[i] = char_width;
                } else if (i+1 < len && IS_SURROGATE_PAIR(text[i],text[i+1])) {
                    lpDx[i] = 0;
                    i++;
                    lpDx[i] = char_width;
                } else if (IS_LOW_VARSEL(text[i])) {
                    if (i > 0) lpDx[i-1] = 0;
                    lpDx[i] = char_width;
                }
            }
        }

        /* We're using a private area for direct to font. (512 chars.) */
        if (wgs->ucsdata.dbcs_screenfont &&
            (text[0] & CSET_MASK) == CSET_ACP) {
            /* Ho Hum, dbcs fonts are a PITA! */
            /* To display on W9x I have to convert to UCS */
            int nlen, mptr;

            sgrowarray(wbuf, wbuflen, len);
            for (nlen = mptr = 0; mptr<len; mptr++) {
                wbuf[nlen] = 0xFFFD;
                if (IsDBCSLeadByteEx(wgs->ucsdata.font_codepage,
                                     (BYTE) text[mptr])) {
                    char dbcstext[2];
                    dbcstext[0] = text[mptr] & 0xFF;
                    dbcstext[1] = text[mptr+1] & 0xFF;
                    lpDx[nlen] += char_width;
                    MultiByteToWideChar(
                        wgs->ucsdata.font_codepage, MB_USEGLYPHCHARS,
                        dbcstext, 2, wbuf+nlen, 1);
                    mptr++;
                } else {
                    char dbcstext[1];
                    dbcstext[0] = text[mptr] & 0xFF;
                    MultiByteToWideChar(
                        wgs->ucsdata.font_codepage, MB_USEGLYPHCHARS,
                        dbcstext, 1, wbuf+nlen, 1);
                }
                nlen++;
            }
            if (nlen <= 0)
                goto out;                /* Eeek! */

            ExtTextOutW(
                wgs->wintw_hdc, x + xoffset,
                y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                ETO_CLIPPED | (opaque ? ETO_OPAQUE : 0),
                &line_box, wbuf, nlen, (use_lpDx ? lpDx : NULL));
            if (wgs->bold_font_mode == BOLD_SHADOW && (attr & ATTR_BOLD)) {
                SetBkMode(wgs->wintw_hdc, TRANSPARENT);
                ExtTextOutW(
                    wgs->wintw_hdc, x + xoffset - 1,
                    y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                    ETO_CLIPPED, &line_box, wbuf, nlen,
                    (use_lpDx ? lpDx : NULL));
            }

            lpDx[0] = -1;
        } else if (DIRECT_FONT(text[0])) {
            sgrowarray(cbuf, cbuflen, len);
            for (size_t i = 0; i < len; i++)
                cbuf[i] = text[i] & 0xFF;

            ExtTextOut(
                wgs->wintw_hdc, x + xoffset,
                y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                ETO_CLIPPED | (opaque ? ETO_OPAQUE : 0),
                &line_box, cbuf, len, (use_lpDx ? lpDx : NULL));
            if (wgs->bold_font_mode == BOLD_SHADOW && (attr & ATTR_BOLD)) {
                SetBkMode(wgs->wintw_hdc, TRANSPARENT);

                /* GRR: This draws the character outside its box and
                 * can leave 'droppings' even with the clip box! I
                 * suppose I could loop it one character at a time ...
                 * yuk.
                 *
                 * Or ... I could do a test print with "W", and use +1
                 * or -1 for this shift depending on if the leftmost
                 * column is blank...
                 */
                ExtTextOut(
                    wgs->wintw_hdc, x + xoffset - 1,
                    y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                    ETO_CLIPPED, &line_box, cbuf, len,
                    (use_lpDx ? lpDx : NULL));
            }
        } else {
            /* And 'normal' unicode characters */
            sgrowarray(wbuf, wbuflen, len);
            for (int i = 0; i < len; i++)
                wbuf[i] = text[i];

            /* print Glyphs as they are, without Windows' Shaping*/
            general_textout(
                wgs, wgs->wintw_hdc, x + xoffset,
                y - wgs->font_height * (lattr==LATTR_BOT) + text_adjust,
                &line_box, wbuf, len, lpDx,
                opaque && !(attr & TATTR_COMBINING));

            /* And the shadow bold hack. */
            if (wgs->bold_font_mode == BOLD_SHADOW && (attr & ATTR_BOLD)) {
                SetBkMode(wgs->wintw_hdc, TRANSPARENT);
                ExtTextOutW(
                    wgs->wintw_hdc, x + xoffset - 1,
                    y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                    ETO_CLIPPED, &line_box, wbuf, len,
                    (use_lpDx ? lpDx : NULL));
            }
        }

        /*
         * If we're looping round again, stop erasing the background
         * rectangle.
         */
        SetBkMode(wgs->wintw_hdc, TRANSPARENT);
        opaque = false;
    }

    if (lattr != LATTR_TOP && 
        (force_manual_underline || (wgs->und_mode == UND_LINE &&
                                    (attr & ATTR_UNDER))))
        draw_horizontal_line_on_text(wgs, wgs->descent, lattr, line_box, fg);

    if (attr & ATTR_STRIKE)
        draw_horizontal_line_on_text(wgs, wgs->font_strikethrough_y, lattr,
                                     line_box, fg);

  out:
    sfree(lpDx);
    sfree(wbuf);
    sfree(cbuf);
}

/*
 * Wrapper that handles combining characters.
 */
static void wintw_draw_text(
    TermWin *tw, int x, int y, wchar_t *text, int len,
    unsigned long attr, int lattr, truecolour truecolour)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (attr & TATTR_COMBINING) {
        unsigned long a = 0;
        int len0 = 1;
        /* don't divide SURROGATE PAIR and VARIATION SELECTOR */
        if (len >= 2 && IS_SURROGATE_PAIR(text[0], text[1]))
            len0 = 2;
        if (len-len0 >= 1 && IS_LOW_VARSEL(text[len0])) {
            attr &= ~TATTR_COMBINING;
            do_text_internal(wgs, x, y, text, len0+1, attr, lattr, truecolour);
            text += len0+1;
            len -= len0+1;
            a = TATTR_COMBINING;
        } else if (len-len0 >= 2 && IS_HIGH_VARSEL(text[len0], text[len0+1])) {
            attr &= ~TATTR_COMBINING;
            do_text_internal(wgs, x, y, text, len0+2, attr, lattr, truecolour);
            text += len0+2;
            len -= len0+2;
            a = TATTR_COMBINING;
        } else {
            attr &= ~TATTR_COMBINING;
        }

        while (len--) {
            if (len >= 1 && IS_SURROGATE_PAIR(text[0], text[1])) {
                do_text_internal(wgs, x, y, text, 2, attr | a, lattr,
                                 truecolour);
                len--;
                text++;
            } else
                do_text_internal(wgs, x, y, text, 1, attr | a, lattr,
                                 truecolour);

            text++;
            a = TATTR_COMBINING;
        }
    } else
        do_text_internal(wgs, x, y, text, len, attr, lattr, truecolour);
}

static void wintw_draw_cursor(
    TermWin *tw, int x, int y, wchar_t *text, int len,
    unsigned long attr, int lattr, truecolour truecolour)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    int fnt_width;
    int char_width;
    int ctype = wgs->cursor_type;

    lattr &= LATTR_MODE;

    if ((attr & ATTR_ACTCURS) &&
        (ctype == CURSOR_BLOCK || wgs->term->big_cursor)) {
        if (*text != UCSWIDE) {
            win_draw_text(tw, x, y, text, len, attr, lattr, truecolour);
            return;
        }
        ctype = CURSOR_VERTICAL_LINE;
        attr |= ATTR_RIGHTCURS;
    }

    fnt_width = char_width = wgs->font_width * (1 + (lattr != LATTR_NORM));
    if (attr & ATTR_WIDE)
        char_width *= 2;
    x *= fnt_width;
    y *= wgs->font_height;
    x += wgs->offset_width;
    y += wgs->offset_height;

    if ((attr & ATTR_PASCURS) &&
        (ctype == CURSOR_BLOCK || wgs->term->big_cursor)) {
        POINT pts[5];
        HPEN oldpen;
        pts[0].x = pts[1].x = pts[4].x = x;
        pts[2].x = pts[3].x = x + char_width - 1;
        pts[0].y = pts[3].y = pts[4].y = y;
        pts[1].y = pts[2].y = y + wgs->font_height - 1;
        oldpen = SelectObject(wgs->wintw_hdc,
                              CreatePen(PS_SOLID, 0, wgs->colours[261]));
        Polyline(wgs->wintw_hdc, pts, 5);
        oldpen = SelectObject(wgs->wintw_hdc, oldpen);
        DeleteObject(oldpen);
    } else if ((attr & (ATTR_ACTCURS | ATTR_PASCURS)) &&
               ctype != CURSOR_BLOCK) {
        int startx, starty, dx, dy, length, i;
        if (ctype == CURSOR_UNDERLINE) {
            startx = x;
            starty = y + wgs->descent;
            dx = 1;
            dy = 0;
            length = char_width;
        } else /* ctype == CURSOR_VERTICAL_LINE */ {
            int xadjust = 0;
            if (attr & ATTR_RIGHTCURS)
                xadjust = char_width - 1;
            startx = x + xadjust;
            starty = y;
            dx = 0;
            dy = 1;
            length = wgs->font_height;
        }
        if (attr & ATTR_ACTCURS) {
            HPEN oldpen;
            oldpen =
                SelectObject(wgs->wintw_hdc,
                             CreatePen(PS_SOLID, 0, wgs->colours[261]));
            MoveToEx(wgs->wintw_hdc, startx, starty, NULL);
            LineTo(wgs->wintw_hdc, startx + dx * length, starty + dy * length);
            oldpen = SelectObject(wgs->wintw_hdc, oldpen);
            DeleteObject(oldpen);
        } else {
            for (i = 0; i < length; i++) {
                if (i % 2 == 0) {
                    SetPixel(wgs->wintw_hdc, startx, starty,
                             wgs->colours[261]);
                }
                startx += dx;
                starty += dy;
            }
        }
    }
}

static void wintw_draw_trust_sigil(TermWin *tw, int x, int y)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);

    x *= wgs->font_width;
    y *= wgs->font_height;
    x += wgs->offset_width;
    y += wgs->offset_height;

    DrawIconEx(wgs->wintw_hdc, x, y, trust_icon,
               wgs->font_width * 2, wgs->font_height, 0, NULL, DI_NORMAL);
}

/* This function gets the actual width of a character in the normal font.
 */
static int wintw_char_width(TermWin *tw, int uc)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    int ibuf = 0;

    /* If the font max is the same as the font ave width then this
     * function is a no-op.
     */
    if (!wgs->font_dualwidth) return 1;

    switch (uc & CSET_MASK) {
      case CSET_ASCII:
        uc = wgs->ucsdata.unitab_line[uc & 0xFF];
        break;
      case CSET_LINEDRW:
        uc = wgs->ucsdata.unitab_xterm[uc & 0xFF];
        break;
      case CSET_SCOACS:
        uc = wgs->ucsdata.unitab_scoacs[uc & 0xFF];
        break;
    }
    if (DIRECT_FONT(uc)) {
        if (wgs->ucsdata.dbcs_screenfont) return 1;

        /* Speedup, I know of no font where ascii is the wrong width */
        if ((uc&~CSET_MASK) >= ' ' && (uc&~CSET_MASK)<= '~')
            return 1;

        if ( (uc & CSET_MASK) == CSET_ACP ) {
            SelectObject(wgs->wintw_hdc, wgs->fonts[FONT_NORMAL]);
        } else if ( (uc & CSET_MASK) == CSET_OEMCP ) {
            another_font(wgs, FONT_OEM);
            if (!wgs->fonts[FONT_OEM]) return 0;

            SelectObject(wgs->wintw_hdc, wgs->fonts[FONT_OEM]);
        } else
            return 0;

        if (GetCharWidth32(wgs->wintw_hdc, uc & ~CSET_MASK,
                           uc & ~CSET_MASK, &ibuf) != 1 &&
            GetCharWidth(wgs->wintw_hdc, uc & ~CSET_MASK,
                         uc & ~CSET_MASK, &ibuf) != 1)
            return 0;
    } else {
        /* Speedup, I know of no font where ascii is the wrong width */
        if (uc >= ' ' && uc <= '~') return 1;

        SelectObject(wgs->wintw_hdc, wgs->fonts[FONT_NORMAL]);
        if (GetCharWidth32W(wgs->wintw_hdc, uc, uc, &ibuf) == 1)
            /* Okay that one worked */ ;
        else if (GetCharWidthW(wgs->wintw_hdc, uc, uc, &ibuf) == 1)
            /* This should work on 9x too, but it's "精度较低" */ ;
        else
            return 0;
    }

    ibuf += wgs->font_width / 2 -1;
    ibuf /= wgs->font_width;

    return ibuf;
}

DECL_WINDOWS_FUNCTION(static, BOOL, FlashWindowEx, (PFLASHWINFO));
DECL_WINDOWS_FUNCTION(static, BOOL, ToUnicodeEx,
                      (UINT, UINT, const BYTE *, LPWSTR, int, UINT, HKL));
DECL_WINDOWS_FUNCTION(static, BOOL, PlaySoundW, (LPCWSTR, HMODULE, DWORD));
DECL_WINDOWS_FUNCTION(static, BOOL, PlaySoundA, (LPCSTR, HMODULE, DWORD));

static void init_winfuncs(void)
{
    HMODULE user32_module = load_system32_dll("user32.dll");
    HMODULE winmm_module = load_system32_dll("winmm.dll");
    HMODULE shcore_module = load_system32_dll("shcore.dll");
    GET_WINDOWS_FUNCTION(user32_module, FlashWindowEx);
    GET_WINDOWS_FUNCTION(user32_module, ToUnicodeEx);
    GET_WINDOWS_FUNCTION(winmm_module, PlaySoundW);
    GET_WINDOWS_FUNCTION(winmm_module, PlaySoundA);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, GetMonitorInfoA);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, MonitorFromPoint);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, MonitorFromWindow);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(shcore_module, GetDpiForMonitor);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, GetSystemMetricsForDpi);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, AdjustWindowRectExForDpi);
}

/*
 * Translate a WM_(SYS)?KEY(UP|DOWN) message into a string of ASCII
 * codes. Returns number of bytes used, zero to drop the message,
 * -1 to forward the message to Windows, or another negative number
 * to indicate a NUL-terminated "special" string.
 */
static int TranslateKey(WinGuiSeat *wgs, UINT message, WPARAM wParam,
                        LPARAM lParam, unsigned char *output)
{
    BYTE keystate[256];
    int scan, shift_state;
    bool left_alt = false, key_down;
    int r, i;
    unsigned char *p = output;
    int funky_type = conf_get_int(wgs->conf, CONF_funky_type);
    bool no_applic_k = conf_get_bool(wgs->conf, CONF_no_applic_k);
    bool ctrlaltkeys = conf_get_bool(wgs->conf, CONF_ctrlaltkeys);
    bool nethack_keypad = conf_get_bool(wgs->conf, CONF_nethack_keypad);
    char keypad_key = '\0';

    HKL kbd_layout = GetKeyboardLayout(0);

    r = GetKeyboardState(keystate);
    if (!r)
        memset(keystate, 0, sizeof(keystate));
    else {
#if 0
#define SHOW_TOASCII_RESULT
        {                              /* Tell us all about key events */
            static BYTE oldstate[256];
            static int first = 1;
            static int scan;
            int ch;
            if (first)
                memcpy(oldstate, keystate, sizeof(oldstate));
            first = 0;

            if ((HIWORD(lParam) & (KF_UP | KF_REPEAT)) == KF_REPEAT) {
                debug("+");
            } else if ((HIWORD(lParam) & KF_UP)
                       && scan == (HIWORD(lParam) & 0xFF)) {
                debug(". U");
            } else {
                debug(".\n");
                if (wParam >= VK_F1 && wParam <= VK_F20)
                    debug("K_F%d", wParam + 1 - VK_F1);
                else
                    switch (wParam) {
                      case VK_SHIFT:
                        debug("SHIFT");
                        break;
                      case VK_CONTROL:
                        debug("CTRL");
                        break;
                      case VK_MENU:
                        debug("ALT");
                        break;
                      default:
                        debug("VK_%02x", wParam);
                    }
                if (message == WM_SYSKEYDOWN || message == WM_SYSKEYUP)
                    debug("*");
                debug(", S%02x", scan = (HIWORD(lParam) & 0xFF));

                ch = MapVirtualKeyEx(wParam, 2, kbd_layout);
                if (ch >= ' ' && ch <= '~')
                    debug(", '%c'", ch);
                else if (ch)
                    debug(", $%02x", ch);

                if ((keystate[VK_SHIFT] & 0x80) != 0)
                    debug(", S");
                if ((keystate[VK_CONTROL] & 0x80) != 0)
                    debug(", C");
                if ((HIWORD(lParam) & KF_EXTENDED))
                    debug(", E");
                if ((HIWORD(lParam) & KF_UP))
                    debug(", U");
            }

            if ((HIWORD(lParam) & (KF_UP | KF_REPEAT)) == KF_REPEAT);
            else if ((HIWORD(lParam) & KF_UP))
                oldstate[wParam & 0xFF] ^= 0x80;
            else
                oldstate[wParam & 0xFF] ^= 0x81;

            for (ch = 0; ch < 256; ch++)
                if (oldstate[ch] != keystate[ch])
                    debug(", M%02x=%02x", ch, keystate[ch]);

            memcpy(oldstate, keystate, sizeof(oldstate));
        }
#endif

        if (wParam == VK_MENU && (HIWORD(lParam) & KF_EXTENDED)) {
            keystate[VK_RMENU] = keystate[VK_MENU];
        }


        /* Nastiness with NUMLock - Shift-NUMLock is left alone though */
        if ((funky_type == FUNKY_VT400 ||
             (funky_type <= FUNKY_LINUX && wgs->term->app_keypad_keys &&
              !no_applic_k))
            && wParam == VK_NUMLOCK && !(keystate[VK_SHIFT] & 0x80)) {

            wParam = VK_EXECUTE;

            /* UnToggle NUMLock */
            if ((HIWORD(lParam) & (KF_UP | KF_REPEAT)) == 0)
                keystate[VK_NUMLOCK] ^= 1;
        }

        /* And write back the 'adjusted' state */
        SetKeyboardState(keystate);
    }

    /* Disable Auto repeat if required */
    if (wgs->term->repeat_off &&
        (HIWORD(lParam) & (KF_UP | KF_REPEAT)) == KF_REPEAT)
        return 0;

    if ((HIWORD(lParam) & KF_ALTDOWN) && (keystate[VK_RMENU] & 0x80) == 0)
        left_alt = true;

    key_down = ((HIWORD(lParam) & KF_UP) == 0);

    /* Make sure Ctrl-ALT is not the same as AltGr for ToAscii unless told. */
    if (left_alt && (keystate[VK_CONTROL] & 0x80)) {
        if (ctrlaltkeys)
            keystate[VK_MENU] = 0;
        else {
            keystate[VK_RMENU] = 0x80;
            left_alt = false;
        }
    }

    scan = (HIWORD(lParam) & (KF_UP | KF_EXTENDED | 0xFF));
    shift_state = ((keystate[VK_SHIFT] & 0x80) != 0)
        + ((keystate[VK_CONTROL] & 0x80) != 0) * 2;

    /* Note if AltGr was pressed and if it was used as a compose key */
    if (!wgs->compose_state) {
        wgs->compose_keycode = 0x100;
        if (conf_get_bool(wgs->conf, CONF_compose_key)) {
            if (wParam == VK_MENU && (HIWORD(lParam) & KF_EXTENDED))
                wgs->compose_keycode = wParam;
        }
        if (wParam == VK_APPS)
            wgs->compose_keycode = wParam;
    }

    if (wParam == wgs->compose_keycode) {
        if (wgs->compose_state == 0 &&
            (HIWORD(lParam) & (KF_UP | KF_REPEAT)) == 0)
            wgs->compose_state = 1;
        else if (wgs->compose_state == 1 && (HIWORD(lParam) & KF_UP))
            wgs->compose_state = 2;
        else
            wgs->compose_state = 0;
    } else if (wgs->compose_state == 1 && wParam != VK_CONTROL)
        wgs->compose_state = 0;

    if (wgs->compose_state > 1 && left_alt)
        wgs->compose_state = 0;

    /* Sanitize the number pad if not using a PC NumPad */
    if (left_alt || (wgs->term->app_keypad_keys && !no_applic_k
                     && funky_type != FUNKY_XTERM) ||
        funky_type == FUNKY_VT400 || nethack_keypad || wgs->compose_state) {
        if ((HIWORD(lParam) & KF_EXTENDED) == 0) {
            int nParam = 0;
            switch (wParam) {
              case VK_INSERT:
                nParam = VK_NUMPAD0;
                break;
              case VK_END:
                nParam = VK_NUMPAD1;
                break;
              case VK_DOWN:
                nParam = VK_NUMPAD2;
                break;
              case VK_NEXT:
                nParam = VK_NUMPAD3;
                break;
              case VK_LEFT:
                nParam = VK_NUMPAD4;
                break;
              case VK_CLEAR:
                nParam = VK_NUMPAD5;
                break;
              case VK_RIGHT:
                nParam = VK_NUMPAD6;
                break;
              case VK_HOME:
                nParam = VK_NUMPAD7;
                break;
              case VK_UP:
                nParam = VK_NUMPAD8;
                break;
              case VK_PRIOR:
                nParam = VK_NUMPAD9;
                break;
              case VK_DELETE:
                nParam = VK_DECIMAL;
                break;
            }
            if (nParam) {
                if (keystate[VK_NUMLOCK] & 1)
                    shift_state |= 1;
                wParam = nParam;
            }
        }
    }

    /* If a key is pressed and AltGr is not active */
    if (key_down && (keystate[VK_RMENU] & 0x80) == 0 && !wgs->compose_state) {
        /* Okay, prepare for most alts then ... */
        if (left_alt)
            *p++ = '\033';

        /* Lets see if it's a pattern we know all about ... */
        if (wParam == VK_PRIOR && shift_state == 1) {
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_PAGEUP, 0);
            return 0;
        }
        if (wParam == VK_PRIOR && shift_state == 3) { /* ctrl-shift-pageup */
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_TOP, 0);
            return 0;
        }
        if (wParam == VK_NEXT && shift_state == 3) { /* ctrl-shift-pagedown */
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_BOTTOM, 0);
            return 0;
        }

        if (wParam == VK_PRIOR && shift_state == 2) {
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_LINEUP, 0);
            return 0;
        }
        if (wParam == VK_NEXT && shift_state == 1) {
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_PAGEDOWN, 0);
            return 0;
        }
        if (wParam == VK_NEXT && shift_state == 2) {
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_LINEDOWN, 0);
            return 0;
        }
        if ((wParam == VK_PRIOR || wParam == VK_NEXT) && shift_state == 3) {
            term_scroll_to_selection(wgs->term, (wParam == VK_PRIOR ? 0 : 1));
            return 0;
        }
        if (wParam == VK_INSERT && shift_state == 2) {
            switch (conf_get_int(wgs->conf, CONF_ctrlshiftins)) {
              case CLIPUI_IMPLICIT:
                break;          /* no need to re-copy to CLIP_LOCAL */
              case CLIPUI_EXPLICIT:
                term_request_copy(wgs->term, clips_system,
                                  lenof(clips_system));
                break;
              default:
                break;
            }
            return 0;
        }
        if (wParam == VK_INSERT && shift_state == 1) {
            switch (conf_get_int(wgs->conf, CONF_ctrlshiftins)) {
              case CLIPUI_IMPLICIT:
                term_request_paste(wgs->term, CLIP_LOCAL);
                break;
              case CLIPUI_EXPLICIT:
                term_request_paste(wgs->term, CLIP_SYSTEM);
                break;
              default:
                break;
            }
            return 0;
        }
        if (wParam == 'C' && shift_state == 3) {
            switch (conf_get_int(wgs->conf, CONF_ctrlshiftcv)) {
              case CLIPUI_IMPLICIT:
                break;          /* no need to re-copy to CLIP_LOCAL */
              case CLIPUI_EXPLICIT:
                term_request_copy(wgs->term, clips_system,
                                  lenof(clips_system));
                break;
              default:
                break;
            }
            return 0;
        }
        if (wParam == 'V' && shift_state == 3) {
            switch (conf_get_int(wgs->conf, CONF_ctrlshiftcv)) {
              case CLIPUI_IMPLICIT:
                term_request_paste(wgs->term, CLIP_LOCAL);
                break;
              case CLIPUI_EXPLICIT:
                term_request_paste(wgs->term, CLIP_SYSTEM);
                break;
              default:
                break;
            }
            return 0;
        }
        if (left_alt && wParam == VK_F4 &&
            conf_get_bool(wgs->conf, CONF_alt_f4)) {
            return -1;
        }
        if (left_alt && wParam == VK_SPACE &&
            conf_get_bool(wgs->conf, CONF_alt_space)) {
            SendMessage(wgs->term_hwnd, WM_SYSCOMMAND, SC_KEYMENU, 0);
            return -1;
        }
        if (left_alt && wParam == VK_RETURN &&
            conf_get_bool(wgs->conf, CONF_fullscreenonaltenter) &&
            (conf_get_int(wgs->conf, CONF_resize_action) != RESIZE_DISABLED)) {
            if ((HIWORD(lParam) & (KF_UP | KF_REPEAT)) != KF_REPEAT)
                flip_full_screen(wgs);
            return -1;
        }
        /* Control-Numlock for app-keypad mode switch */
        if (wParam == VK_PAUSE && shift_state == 2) {
            wgs->term->app_keypad_keys = !wgs->term->app_keypad_keys;
            return 0;
        }

        if (wParam == VK_BACK && shift_state == 0) {    /* Backspace */
            /*
             * Serial consoles (e.g. network switch management ports)
             * are line-edited by the device itself and expect the
             * traditional ASCII BS character, not DEL.  The
             * BackspaceIsDelete setting only makes sense for
             * network sessions, where the remote pty handles the
             * erase character.
             */
            bool bksp_is_delete =
                conf_get_bool(wgs->conf, CONF_bksp_is_delete);
            if (conf_get_int(wgs->conf, CONF_protocol) == PROT_SERIAL)
                bksp_is_delete = false;
            *p++ = bksp_is_delete ? 0x7F : 0x08;
            *p++ = 0;
            return -2;
        }
        if (wParam == VK_BACK && shift_state == 1) {    /* Shift Backspace */
            /* We do the opposite of what is configured */
            bool bksp_is_delete =
                conf_get_bool(wgs->conf, CONF_bksp_is_delete);
            if (conf_get_int(wgs->conf, CONF_protocol) == PROT_SERIAL)
                bksp_is_delete = true;
            *p++ = bksp_is_delete ? 0x08 : 0x7F;
            *p++ = 0;
            return -2;
        }
        if (wParam == VK_TAB && shift_state == 1) {     /* Shift tab */
            *p++ = 0x1B;
            *p++ = '[';
            *p++ = 'Z';
            return p - output;
        }
        if (wParam == VK_SPACE && shift_state == 2) {   /* Ctrl-Space */
            *p++ = 0;
            return p - output;
        }
        if (wParam == VK_SPACE && shift_state == 3) {   /* Ctrl-Shift-Space */
            *p++ = 160;
            return p - output;
        }
        if (wParam == VK_CANCEL && shift_state == 2) {  /* Ctrl-Break */
            if (wgs->backend)
                backend_special(wgs->backend, SS_BRK, 0);
            return 0;
        }
        if (wParam == VK_PAUSE) {      /* Break/Pause */
            *p++ = 26;
            *p++ = 0;
            return -2;
        }
        /* Control-2 to Control-8 are special */
        if (shift_state == 2 && wParam >= '2' && wParam <= '8') {
            *p++ = "\000\033\034\035\036\037\177"[wParam - '2'];
            return p - output;
        }
        if (shift_state == 2 && (wParam == 0xBD || wParam == 0xBF)) {
            *p++ = 0x1F;
            return p - output;
        }
        if (shift_state == 2 && (wParam == 0xDF || wParam == 0xDC)) {
            *p++ = 0x1C;
            return p - output;
        }
        if (shift_state == 3 && wParam == 0xDE) {
            *p++ = 0x1E;               /* Ctrl-~ == Ctrl-^ in xterm at least */
            return p - output;
        }

        switch (wParam) {
            bool consumed_alt;

          case VK_NUMPAD0: keypad_key = '0'; goto numeric_keypad;
          case VK_NUMPAD1: keypad_key = '1'; goto numeric_keypad;
          case VK_NUMPAD2: keypad_key = '2'; goto numeric_keypad;
          case VK_NUMPAD3: keypad_key = '3'; goto numeric_keypad;
          case VK_NUMPAD4: keypad_key = '4'; goto numeric_keypad;
          case VK_NUMPAD5: keypad_key = '5'; goto numeric_keypad;
          case VK_NUMPAD6: keypad_key = '6'; goto numeric_keypad;
          case VK_NUMPAD7: keypad_key = '7'; goto numeric_keypad;
          case VK_NUMPAD8: keypad_key = '8'; goto numeric_keypad;
          case VK_NUMPAD9: keypad_key = '9'; goto numeric_keypad;
          case VK_DECIMAL: keypad_key = '.'; goto numeric_keypad;
          case VK_ADD: keypad_key = '+'; goto numeric_keypad;
          case VK_SUBTRACT: keypad_key = '-'; goto numeric_keypad;
          case VK_MULTIPLY: keypad_key = '*'; goto numeric_keypad;
          case VK_DIVIDE: keypad_key = '/'; goto numeric_keypad;
          case VK_EXECUTE: keypad_key = 'G'; goto numeric_keypad;
            /* also the case for VK_RETURN below can sometimes come here */
          numeric_keypad:
            /* Left Alt overrides all numeric keypad usage to act as
             * numeric character code input */
            if (left_alt) {
                if (keypad_key >= '0' && keypad_key <= '9')
                    wgs->alt_numberpad_accumulator =
                        wgs->alt_numberpad_accumulator * 10 + keypad_key - '0';
                else
                    wgs->alt_numberpad_accumulator = 0;
                break;
            }

            {
                int nchars = format_numeric_keypad_key(
                    (char *)p, wgs->term, keypad_key,
                    shift_state & 1, shift_state & 2);
                if (!nchars) {
                    /*
                     * If we didn't get an escape sequence out of the
                     * numeric keypad key, then that must be because
                     * we're in Num Lock mode without application
                     * keypad enabled. In that situation we leave this
                     * keypress to the ToUnicode/ToAsciiEx handler
                     * below, which will translate it according to the
                     * appropriate keypad layout (e.g. so that what a
                     * Brit thinks of as keypad '.' can become ',' in
                     * the German layout).
                     *
                     * An exception is the keypad Return key: if we
                     * didn't get an escape sequence for that, we
                     * treat it like ordinary Return, taking into
                     * account Telnet special new line codes and
                     * config options.
                     */
                    if (keypad_key == '\r')
                        goto ordinary_return_key;
                    break;
                }

                p += nchars;
                return p - output;
            }

            int fkey_number;
          case VK_F1: fkey_number = 1; goto numbered_function_key;
          case VK_F2: fkey_number = 2; goto numbered_function_key;
          case VK_F3: fkey_number = 3; goto numbered_function_key;
          case VK_F4: fkey_number = 4; goto numbered_function_key;
          case VK_F5: fkey_number = 5; goto numbered_function_key;
          case VK_F6: fkey_number = 6; goto numbered_function_key;
          case VK_F7: fkey_number = 7; goto numbered_function_key;
          case VK_F8: fkey_number = 8; goto numbered_function_key;
          case VK_F9: fkey_number = 9; goto numbered_function_key;
          case VK_F10: fkey_number = 10; goto numbered_function_key;
          case VK_F11: fkey_number = 11; goto numbered_function_key;
          case VK_F12: fkey_number = 12; goto numbered_function_key;
          case VK_F13: fkey_number = 13; goto numbered_function_key;
          case VK_F14: fkey_number = 14; goto numbered_function_key;
          case VK_F15: fkey_number = 15; goto numbered_function_key;
          case VK_F16: fkey_number = 16; goto numbered_function_key;
          case VK_F17: fkey_number = 17; goto numbered_function_key;
          case VK_F18: fkey_number = 18; goto numbered_function_key;
          case VK_F19: fkey_number = 19; goto numbered_function_key;
          case VK_F20: fkey_number = 20; goto numbered_function_key;
          numbered_function_key:
            consumed_alt = false;
            /*
             * cn: Alt+F1-F12 顶替原来的纯 F1-F12 发往远程：这里不把 Alt
             * 编入序列，稍后把 TranslateKey 在开头加的 ESC 前缀一并去掉，
             * 于是 Alt+F1 发出的字节串与改动前的纯 F1 完全一致。
             * Shift / Ctrl 语义保留（Alt+Shift+F1 仍是 Shift+F1）。
             */
            p += format_function_key((char *)p, wgs->term, fkey_number,
                                     shift_state & 1, shift_state & 2,
                                     false, &consumed_alt);
            if (left_alt)
                consumed_alt = true;   /* 吃掉开头那个 ESC 前缀 */
            if (consumed_alt) {
                /* supersedes the usual prefixing of Esc */
                p -= 1;
                memmove(output, output + 1, p - output);
            }
            return p - output;

            SmallKeypadKey sk_key;
          case VK_HOME: sk_key = SKK_HOME; goto small_keypad_key;
          case VK_END: sk_key = SKK_END; goto small_keypad_key;
          case VK_INSERT: sk_key = SKK_INSERT; goto small_keypad_key;
          case VK_DELETE: sk_key = SKK_DELETE; goto small_keypad_key;
          case VK_PRIOR: sk_key = SKK_PGUP; goto small_keypad_key;
          case VK_NEXT: sk_key = SKK_PGDN; goto small_keypad_key;
          small_keypad_key:
            /* These keys don't generate terminal input with Ctrl */
            if (shift_state & 2)
                break;

            consumed_alt = false;
            p += format_small_keypad_key((char *)p, wgs->term, sk_key,
                                         shift_state & 1, shift_state & 2,
                                         left_alt, &consumed_alt);
            if (consumed_alt) {
                /* supersedes the usual prefixing of Esc */
                p -= 1;
                memmove(output, output + 1, p - output);
            }
            return p - output;

            char xkey;
          case VK_UP: xkey = 'A'; goto arrow_key;
          case VK_DOWN: xkey = 'B'; goto arrow_key;
          case VK_RIGHT: xkey = 'C'; goto arrow_key;
          case VK_LEFT: xkey = 'D'; goto arrow_key;
          case VK_CLEAR: xkey = 'G'; goto arrow_key; /* close enough */
          arrow_key:
            consumed_alt = false;
            p += format_arrow_key((char *)p, wgs->term, xkey, shift_state & 1,
                                  shift_state & 2, left_alt, &consumed_alt);
            if (consumed_alt) {
                /* supersedes the usual prefixing of Esc */
                p -= 1;
                memmove(output, output + 1, p - output);
            }
            return p - output;

          case VK_RETURN:
            if (HIWORD(lParam) & KF_EXTENDED) {
                keypad_key = '\r';
                goto numeric_keypad;
            }
          ordinary_return_key:
            if (shift_state == 0 && wgs->term->cr_lf_return) {
                *p++ = '\r';
                *p++ = '\n';
                return p - output;
            } else {
                *p++ = 0x0D;
                *p++ = 0;
                return -2;
            }
        }
    }

    /* Okay we've done everything interesting; let windows deal with
     * the boring stuff */
    {
        bool capsOn = false;

        /* helg: clear CAPS LOCK state if caps lock switches to cyrillic */
        if (keystate[VK_CAPITAL] != 0 &&
            conf_get_bool(wgs->conf, CONF_xlat_capslockcyr)) {
            capsOn = !left_alt;
            keystate[VK_CAPITAL] = 0;
        }

        wchar_t keys_unicode[3];

        /* XXX how do we know what the max size of the keys array should
         * be is? There's indication on MS' website of an Inquire/InquireEx
         * functioning returning a KBINFO structure which tells us. */
        if (osPlatformId == VER_PLATFORM_WIN32_NT && p_ToUnicodeEx) {
            r = p_ToUnicodeEx(wParam, scan, keystate, keys_unicode,
                              lenof(keys_unicode), 0, kbd_layout);
        } else {
            /* XXX 'keys' parameter is declared in MSDN documentation as
             * 'LPWORD lpChar'.
             * The experience of a French user indicates that on
             * Win98, WORD[] should be passed in, but on Win2K, it should
             * be BYTE[]. German WinXP and my Win2K with "美式国际键盘布局"
             * driver corroborate this.
             * Experimentally I've conditionalised the behaviour on the
             * Win9x/NT split, but I suspect it's worse than that.
             * See wishlist item `win-dead-keys' for more horrible detail
             * and speculations. */
            int i;
            WORD keys[3];
            BYTE keysb[3];
            r = ToAsciiEx(wParam, scan, keystate, keys, 0, kbd_layout);
            if (r > 0) {
                for (i = 0; i < r; i++) {
                    keysb[i] = (BYTE)keys[i];
                }
                MultiByteToWideChar(CP_ACP, 0, (LPCSTR)keysb, r,
                                    keys_unicode, lenof(keys_unicode));
            }
        }
#ifdef SHOW_TOASCII_RESULT
        if (r == 1 && !key_down) {
            if (wgs->alt_numberpad_accumulator) {
                if (in_utf(term) || ucsdata.dbcs_screenfont)
                    debug(", (U+%04x)", wgs->alt_numberpad_accumulator);
                else
                    debug(", LCH(%d)", wgs->alt_numberpad_accumulator);
            } else {
                debug(", ACH(%d)", keys_unicode[0]);
            }
        } else if (r > 0) {
            int r1;
            debug(", ASC(");
            for (r1 = 0; r1 < r; r1++) {
                debug("%s%d", r1 ? "," : "", keys_unicode[r1]);
            }
            debug(")");
        }
#endif
        if (r > 0) {
            WCHAR keybuf;

            p = output;
            for (i = 0; i < r; i++) {
                wchar_t wch = keys_unicode[i];

                if (wgs->compose_state == 2 && wch >= ' ' && wch < 0x80) {
                    wgs->compose_char = wch;
                    wgs->compose_state++;
                    continue;
                }
                if (wgs->compose_state == 3 && wch >= ' ' && wch < 0x80) {
                    int nc;
                    wgs->compose_state = 0;

                    if ((nc = check_compose(wgs->compose_char, wch)) == -1) {
                        MessageBeep(MB_ICONHAND);
                        return 0;
                    }
                    keybuf = nc;
                    term_keyinputw(wgs->term, &keybuf, 1);
                    continue;
                }

                wgs->compose_state = 0;

                if (!key_down) {
                    if (wgs->alt_numberpad_accumulator) {
                        if (in_utf(wgs->term) ||
                            wgs->ucsdata.dbcs_screenfont) {
                            keybuf = wgs->alt_numberpad_accumulator;
                            term_keyinputw(wgs->term, &keybuf, 1);
                        } else {
                            char ch = (char) wgs->alt_numberpad_accumulator;
                            /*
                             * We need not bother about stdin
                             * backlogs here, because in GUI PuTTY
                             * we can't do anything about it
                             * anyway; there's no means of asking
                             * Windows to hold off on KEYDOWN
                             * messages. We _have_ to buffer
                             * everything we're sent.
                             */
                            term_keyinput(wgs->term, -1, &ch, 1);
                        }
                        wgs->alt_numberpad_accumulator = 0;
                    } else {
                        term_keyinputw(wgs->term, &wch, 1);
                    }
                } else {
                    if (capsOn && wch < 0x80) {
                        WCHAR cbuf[2];
                        cbuf[0] = 27;
                        cbuf[1] = xlat_uskbd2cyrllic(wch);
                        term_keyinputw(
                            wgs->term, cbuf+!left_alt, 1+!!left_alt);
                    } else {
                        WCHAR cbuf[2];
                        cbuf[0] = '\033';
                        cbuf[1] = wch;
                        term_keyinputw(
                            wgs->term, cbuf +!left_alt, 1+!!left_alt);
                    }
                }
                show_mouseptr(wgs, false);
            }

            return p - output;
        }
    }

    /*
     * ALT alone may or may not want to bring up the System menu.
     * If it's not meant to, we return 0 on presses or releases of
     * ALT, to show that we've swallowed the keystroke. Otherwise
     * we return -1, which means Windows will give the keystroke
     * its default handling (i.e. bring up the System menu).
     */
    if (wParam == VK_MENU && !conf_get_bool(wgs->conf, CONF_alt_only))
        return 0;

    return -1;
}

static void wintw_set_title(TermWin *tw, const char *title, int codepage)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    wchar_t *new_window_name = dup_mb_to_wc(codepage, title);
    if (!wcscmp(new_window_name, wgs->window_name)) {
        sfree(new_window_name);
        return;
    }
    sfree(wgs->window_name);
    wgs->window_name = new_window_name;
    if (conf_get_bool(wgs->conf, CONF_win_name_always) ||
        !IsIconic(wgs->term_hwnd))
        sw_SetWindowText(wgs->term_hwnd, wgs->window_name);
}

static void wintw_set_icon_title(TermWin *tw, const char *title, int codepage)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    wchar_t *new_icon_name = dup_mb_to_wc(codepage, title);
    if (!wcscmp(new_icon_name, wgs->icon_name)) {
        sfree(new_icon_name);
        return;
    }
    sfree(wgs->icon_name);
    wgs->icon_name = new_icon_name;
    if (!conf_get_bool(wgs->conf, CONF_win_name_always) &&
        IsIconic(wgs->term_hwnd))
        sw_SetWindowText(wgs->term_hwnd, wgs->icon_name);
}

static void wintw_set_scrollbar(TermWin *tw, int total, int start, int page)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    SCROLLINFO si;

    if (!conf_get_bool(wgs->conf, is_full_screen(wgs) ?
                       CONF_scrollbar_in_fullscreen : CONF_scrollbar))
        return;

    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = total - 1;
    si.nPage = page;
    si.nPos = start;
    if (wgs->term_hwnd)
        SetScrollInfo(wgs->term_hwnd, SB_VERT, &si, true);
}

static bool wintw_setup_draw_ctx(TermWin *tw)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    assert(!wgs->wintw_hdc);
    wgs->wintw_hdc = make_hdc(wgs);
    return wgs->wintw_hdc != NULL;
}

static void wintw_free_draw_ctx(TermWin *tw)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    assert(wgs->wintw_hdc);
    free_hdc(wgs, wgs->wintw_hdc);
    wgs->wintw_hdc = NULL;
}

/*
 * Set up the colour palette.
 */
static void init_palette(WinGuiSeat *wgs)
{
    wgs->pal = NULL;
    wgs->logpal = snew_plus(
        LOGPALETTE, (OSC4_NCOLOURS - 1) * sizeof(PALETTEENTRY));
    wgs->logpal->palVersion = 0x300;
    wgs->logpal->palNumEntries = OSC4_NCOLOURS;
    for (unsigned i = 0; i < OSC4_NCOLOURS; i++)
        wgs->logpal->palPalEntry[i].peFlags = PC_NOCOLLAPSE;
}

static void wintw_palette_set(TermWin *tw, unsigned start,
                              unsigned ncolours, const rgb *colours_in)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    assert(start <= OSC4_NCOLOURS);
    assert(ncolours <= OSC4_NCOLOURS - start);

    for (unsigned i = 0; i < ncolours; i++) {
        const rgb *in = &colours_in[i];
        PALETTEENTRY *out = &wgs->logpal->palPalEntry[i + start];
        out->peRed = in->r;
        out->peGreen = in->g;
        out->peBlue = in->b;
        wgs->colours[i + start] =
            RGB(in->r, in->g, in->b) ^ wgs->colorref_modifier;
    }

    bool got_new_palette = false;

    if (!wgs->tried_pal && conf_get_bool(wgs->conf, CONF_try_palette)) {
        HDC hdc = GetDC(wgs->term_hwnd);
        if (GetDeviceCaps(hdc, RASTERCAPS) & RC_PALETTE) {
            wgs->pal = CreatePalette(wgs->logpal);
            if (wgs->pal) {
                SelectPalette(hdc, wgs->pal, false);
                RealizePalette(hdc);
                SelectPalette(hdc, GetStockObject(DEFAULT_PALETTE), false);

                /* Convert all RGB() values in colours[] into PALETTERGB(),
                 * and ensure we stick to that later */
                wgs->colorref_modifier = PALETTERGB(0, 0, 0) ^ RGB(0, 0, 0);
                for (unsigned i = 0; i < OSC4_NCOLOURS; i++)
                    wgs->colours[i] ^= wgs->colorref_modifier;

                /* Inhibit the SetPaletteEntries call below */
                got_new_palette = true;
            }
        }
        ReleaseDC(wgs->term_hwnd, hdc);
        wgs->tried_pal = true;
    }

    if (wgs->pal && !got_new_palette) {
        /* We already had a palette, so replace the changed colours in the
         * existing one. */
        SetPaletteEntries(wgs->pal, start, ncolours,
                          wgs->logpal->palPalEntry + start);

        HDC hdc = make_hdc(wgs);
        UnrealizeObject(wgs->pal);
        RealizePalette(hdc);
        free_hdc(wgs, hdc);
    }

    if (start <= OSC4_COLOUR_bg && OSC4_COLOUR_bg < start + ncolours) {
        /* If Default Background changes, we need to ensure any space between
         * the text area and the window border is redrawn. */
        InvalidateRect(wgs->term_hwnd, NULL, true);
    }
}

void write_aclip(HWND hwnd, int clipboard, char *data, int len)
{
    HGLOBAL clipdata;
    void *lock;

    if (clipboard != CLIP_SYSTEM)
        return;

    clipdata = GlobalAlloc(GMEM_DDESHARE | GMEM_MOVEABLE, len + 1);
    if (!clipdata)
        return;
    lock = GlobalLock(clipdata);
    if (!lock)
        return;
    memcpy(lock, data, len);
    ((unsigned char *) lock)[len] = 0;
    GlobalUnlock(clipdata);

    if (OpenClipboard(hwnd)) {
        EmptyClipboard();
        SetClipboardData(CF_TEXT, clipdata);
        CloseClipboard();
    } else
        GlobalFree(clipdata);
}

typedef struct _rgbindex {
    int index;
    COLORREF ref;
} rgbindex;

int cmpCOLORREF(void *va, void *vb)
{
    COLORREF a = ((rgbindex *)va)->ref;
    COLORREF b = ((rgbindex *)vb)->ref;
    return (a < b) ? -1 : (a > b) ? +1 : 0;
}

/*
 * Note: unlike write_aclip() this will not append a nul.
 */
static void wintw_clip_write(
    TermWin *tw, int clipboard, wchar_t *data, int *attr,
    truecolour *truecolour, int len, bool must_deselect)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    HGLOBAL clipdata, clipdata2, clipdata3;
    int len2;
    void *lock, *lock2, *lock3;

    if (clipboard != CLIP_SYSTEM)
        return;

    len2 = WideCharToMultiByte(CP_ACP, 0, data, len, 0, 0, NULL, NULL);

    clipdata = GlobalAlloc(GMEM_DDESHARE | GMEM_MOVEABLE,
                           len * sizeof(wchar_t));
    clipdata2 = GlobalAlloc(GMEM_DDESHARE | GMEM_MOVEABLE, len2);

    if (!clipdata || !clipdata2) {
        if (clipdata)
            GlobalFree(clipdata);
        if (clipdata2)
            GlobalFree(clipdata2);
        return;
    }
    if (!(lock = GlobalLock(clipdata))) {
        GlobalFree(clipdata);
        GlobalFree(clipdata2);
        return;
    }
    if (!(lock2 = GlobalLock(clipdata2))) {
        GlobalUnlock(clipdata);
        GlobalFree(clipdata);
        GlobalFree(clipdata2);
        return;
    }

    memcpy(lock, data, len * sizeof(wchar_t));
    WideCharToMultiByte(CP_ACP, 0, data, len, lock2, len2, NULL, NULL);

    if (conf_get_bool(wgs->conf, CONF_rtf_paste)) {
        wchar_t unitab[256];
        strbuf *rtf = strbuf_new();
        unsigned char *tdata = (unsigned char *)lock2;
        wchar_t *udata = (wchar_t *)lock;
        int uindex = 0, tindex = 0;
        int multilen, blen, alen, i;
        char before[16], after[4];
        int fgcolour,  lastfgcolour  = -1;
        int bgcolour,  lastbgcolour  = -1;
        COLORREF fg,   lastfg = -1;
        COLORREF bg,   lastbg = -1;
        int attrBold,  lastAttrBold  = 0;
        int attrUnder, lastAttrUnder = 0;
        int palette[OSC4_NCOLOURS];
        int numcolours;
        tree234 *rgbtree = NULL;
        FontSpec *font = conf_get_fontspec(wgs->conf, CONF_font);

        get_unitab(CP_ACP, unitab, 0);

        put_fmt(
            rtf, "{\\rtf1\\ansi\\deff0{\\fonttbl\\f0\\fmodern %s;}\\f0\\fs%d",
            font->name, font->height*2);

        /*
         * Add colour palette
         * {\colortbl ;\red255\green0\blue0;\red0\green0\blue128;}
         */

        /*
         * First - Determine all colours in use
         *    o  Foregound and background colours share the same palette
         */
        if (attr) {
            memset(palette, 0, sizeof(palette));
            for (i = 0; i < (len-1); i++) {
                fgcolour = ((attr[i] & ATTR_FGMASK) >> ATTR_FGSHIFT);
                bgcolour = ((attr[i] & ATTR_BGMASK) >> ATTR_BGSHIFT);

                if (attr[i] & ATTR_REVERSE) {
                    int tmpcolour = fgcolour;   /* Swap foreground and background */
                    fgcolour = bgcolour;
                    bgcolour = tmpcolour;
                }

                if (wgs->bold_colours && (attr[i] & ATTR_BOLD)) {
                    if (fgcolour  <   8)        /* ANSI colours */
                        fgcolour +=   8;
                    else if (fgcolour >= 256)   /* Default colours */
                        fgcolour ++;
                }

                if ((attr[i] & ATTR_BLINK)) {
                    if (bgcolour  <   8)        /* ANSI colours */
                        bgcolour +=   8;
                    else if (bgcolour >= 256)   /* Default colours */
                        bgcolour ++;
                }

                palette[fgcolour]++;
                palette[bgcolour]++;
            }

            if (truecolour) {
                rgbtree = newtree234(cmpCOLORREF);
                for (i = 0; i < (len-1); i++) {
                    if (truecolour[i].fg.enabled) {
                        rgbindex *rgbp = snew(rgbindex);
                        rgbp->ref = RGB(truecolour[i].fg.r,
                                        truecolour[i].fg.g,
                                        truecolour[i].fg.b);
                        if (add234(rgbtree, rgbp) != rgbp)
                            sfree(rgbp);
                    }
                    if (truecolour[i].bg.enabled) {
                        rgbindex *rgbp = snew(rgbindex);
                        rgbp->ref = RGB(truecolour[i].bg.r,
                                        truecolour[i].bg.g,
                                        truecolour[i].bg.b);
                        if (add234(rgbtree, rgbp) != rgbp)
                            sfree(rgbp);
                    }
                }
            }

            /*
             * Next - Create a reduced palette
             */
            numcolours = 0;
            for (i = 0; i < OSC4_NCOLOURS; i++) {
                if (palette[i] != 0)
                    palette[i]  = ++numcolours;
            }

            if (rgbtree) {
                rgbindex *rgbp;
                for (i = 0; (rgbp = index234(rgbtree, i)) != NULL; i++)
                    rgbp->index = ++numcolours;
            }

            /*
             * Finally - Write the colour table
             */
            put_datapl(rtf, PTRLEN_LITERAL("{\\colortbl ;"));

            for (i = 0; i < OSC4_NCOLOURS; i++) {
                if (palette[i] != 0) {
                    const PALETTEENTRY *pe = &wgs->logpal->palPalEntry[i];
                    put_fmt(rtf, "\\red%d\\green%d\\blue%d;",
                            pe->peRed, pe->peGreen, pe->peBlue);
                }
            }
            if (rgbtree) {
                rgbindex *rgbp;
                for (i = 0; (rgbp = index234(rgbtree, i)) != NULL; i++)
                    put_fmt(rtf, "\\red%d\\green%d\\blue%d;",
                            GetRValue(rgbp->ref), GetGValue(rgbp->ref),
                            GetBValue(rgbp->ref));
            }
            put_datapl(rtf, PTRLEN_LITERAL("}"));
        }

        /*
         * We want to construct a piece of RTF that specifies the
         * same Unicode text. To do this we will read back in
         * parallel from the Unicode data in `udata' and the
         * non-Unicode data in `tdata'. For each character in
         * `tdata' which becomes the right thing in `udata' when
         * looked up in `unitab', we just copy straight over from
         * tdata. For each one that doesn't, we must WCToMB it
         * individually and produce a \u escape sequence.
         *
         * It would probably be more robust to just bite the bullet
         * and WCToMB each individual Unicode character one by one,
         * then MBToWC each one back to see if it was an accurate
         * translation; but that strikes me as a horrifying number
         * of Windows API calls so I want to see if this faster way
         * will work. If it screws up badly we can always revert to
         * the simple and slow way.
         */
        while (tindex < len2 && uindex < len &&
               tdata[tindex] && udata[uindex]) {
            if (tindex + 1 < len2 &&
                tdata[tindex] == '\r' &&
                tdata[tindex+1] == '\n') {
                tindex++;
                uindex++;
            }

            /*
             * Set text attributes
             */
            if (attr) {
                /*
                 * Determine foreground and background colours
                 */
                if (truecolour && truecolour[tindex].fg.enabled) {
                    fgcolour = -1;
                    fg = RGB(truecolour[tindex].fg.r,
                             truecolour[tindex].fg.g,
                             truecolour[tindex].fg.b);
                } else {
                    fgcolour = ((attr[tindex] & ATTR_FGMASK) >> ATTR_FGSHIFT);
                    fg = -1;
                }

                if (truecolour && truecolour[tindex].bg.enabled) {
                    bgcolour = -1;
                    bg = RGB(truecolour[tindex].bg.r,
                             truecolour[tindex].bg.g,
                             truecolour[tindex].bg.b);
                } else {
                    bgcolour = ((attr[tindex] & ATTR_BGMASK) >> ATTR_BGSHIFT);
                    bg = -1;
                }

                if (attr[tindex] & ATTR_REVERSE) {
                    int tmpcolour = fgcolour;       /* Swap foreground and background */
                    fgcolour = bgcolour;
                    bgcolour = tmpcolour;

                    COLORREF tmpref = fg;
                    fg = bg;
                    bg = tmpref;
                }

                if (wgs->bold_colours && (attr[tindex] & ATTR_BOLD) &&
                    (fgcolour >= 0)) {
                    if (fgcolour  <   8)            /* ANSI colours */
                        fgcolour +=   8;
                    else if (fgcolour >= 256)       /* Default colours */
                        fgcolour ++;
                }

                if ((attr[tindex] & ATTR_BLINK) && (bgcolour >= 0)) {
                    if (bgcolour  <   8)            /* ANSI colours */
                        bgcolour +=   8;
                    else if (bgcolour >= 256)       /* Default colours */
                        bgcolour ++;
                }

                /*
                 * Collect other attributes
                 */
                if (wgs->bold_font_mode != BOLD_NONE)
                    attrBold  = attr[tindex] & ATTR_BOLD;
                else
                    attrBold  = 0;

                attrUnder = attr[tindex] & ATTR_UNDER;

                /*
                 * Reverse video
                 *   o  If video isn't reversed, ignore colour attributes for default foregound
                 *      or background.
                 *   o  Special case where bolded text is displayed using the default foregound
                 *      and background colours - force to bolded RTF.
                 */
                if (!(attr[tindex] & ATTR_REVERSE)) {
                    if (bgcolour >= 256)            /* Default color */
                        bgcolour  = -1;             /* No coloring */

                    if (fgcolour >= 256) {          /* Default colour */
                        if (wgs->bold_colours && (fgcolour & 1) &&
                            bgcolour == -1)
                            attrBold = ATTR_BOLD;   /* Emphasize text with bold attribute */

                        fgcolour  = -1;             /* No coloring */
                    }
                }

                /*
                 * Write RTF text attributes
                 */
                if ((lastfgcolour != fgcolour) || (lastfg != fg)) {
                    lastfgcolour  = fgcolour;
                    lastfg        = fg;
                    if (fg == -1) {
                        put_fmt(rtf, "\\cf%d ",
                                (fgcolour >= 0) ? palette[fgcolour] : 0);
                    } else {
                        rgbindex rgb, *rgbp;
                        rgb.ref = fg;
                        if ((rgbp = find234(rgbtree, &rgb, NULL)) != NULL)
                            put_fmt(rtf, "\\cf%d ", rgbp->index);
                    }
                }

                if ((lastbgcolour != bgcolour) || (lastbg != bg)) {
                    lastbgcolour  = bgcolour;
                    lastbg        = bg;
                    if (bg == -1)
                        put_fmt(rtf, "\\highlight%d ",
                                (bgcolour >= 0) ? palette[bgcolour] : 0);
                    else {
                        rgbindex rgb, *rgbp;
                        rgb.ref = bg;
                        if ((rgbp = find234(rgbtree, &rgb, NULL)) != NULL)
                            put_fmt(rtf, "\\highlight%d ", rgbp->index);
                    }
                }

                if (lastAttrBold != attrBold) {
                    lastAttrBold  = attrBold;
                    put_datapl(rtf, attrBold ?
                               PTRLEN_LITERAL("\\b ") :
                               PTRLEN_LITERAL("\\b0 "));
                }

                if (lastAttrUnder != attrUnder) {
                    lastAttrUnder  = attrUnder;
                    put_datapl(rtf, attrUnder ?
                               PTRLEN_LITERAL("\\ul ") :
                               PTRLEN_LITERAL("\\ulnone "));
                }
            }

            if (unitab[tdata[tindex]] == udata[uindex]) {
                multilen = 1;
                before[0] = '\0';
                after[0] = '\0';
                blen = alen = 0;
            } else {
                multilen = WideCharToMultiByte(CP_ACP, 0, unitab+uindex, 1,
                                               NULL, 0, NULL, NULL);
                if (multilen != 1) {
                    blen = sprintf(before, "{\\uc%d\\u%d", (int)multilen,
                                   (int)udata[uindex]);
                    alen = 1; strcpy(after, "}");
                } else {
                    blen = sprintf(before, "\\u%d", (int)udata[uindex]);
                    alen = 0; after[0] = '\0';
                }
            }
            assert(tindex + multilen <= len2);

            put_data(rtf, before, blen);
            for (i = 0; i < multilen; i++) {
                if (tdata[tindex+i] == '\\' ||
                    tdata[tindex+i] == '{' ||
                    tdata[tindex+i] == '}') {
                    put_byte(rtf, '\\');
                    put_byte(rtf, tdata[tindex+i]);
                } else if (tdata[tindex+i] == 0x0D || tdata[tindex+i] == 0x0A) {
                    put_datapl(rtf, PTRLEN_LITERAL("\\par\r\n"));
                } else if (tdata[tindex+i] > 0x7E || tdata[tindex+i] < 0x20) {
                    put_fmt(rtf, "\\'%02x", tdata[tindex+i]);
                } else {
                    put_byte(rtf, tdata[tindex+i]);
                }
            }
            put_data(rtf, after, alen);

            tindex += multilen;
            uindex++;
        }

        put_datapl(rtf, PTRLEN_LITERAL("}\0\0")); /* Terminate RTF stream */

        clipdata3 = GlobalAlloc(GMEM_DDESHARE | GMEM_MOVEABLE, rtf->len);
        if (clipdata3 && (lock3 = GlobalLock(clipdata3)) != NULL) {
            memcpy(lock3, rtf->u, rtf->len);
            GlobalUnlock(clipdata3);
        }
        strbuf_free(rtf);

        if (rgbtree) {
            rgbindex *rgbp;
            while ((rgbp = delpos234(rgbtree, 0)) != NULL)
                sfree(rgbp);
            freetree234(rgbtree);
        }
    } else
        clipdata3 = NULL;

    GlobalUnlock(clipdata);
    GlobalUnlock(clipdata2);

    if (!must_deselect)
        SendMessage(wgs->term_hwnd, WM_IGNORE_CLIP, true, 0);

    if (OpenClipboard(wgs->term_hwnd)) {
        EmptyClipboard();
        SetClipboardData(CF_UNICODETEXT, clipdata);
        SetClipboardData(CF_TEXT, clipdata2);
        if (clipdata3)
            SetClipboardData(RegisterClipboardFormat(CF_RTF), clipdata3);
        CloseClipboard();
    } else {
        GlobalFree(clipdata);
        GlobalFree(clipdata2);
    }

    if (!must_deselect)
        SendMessage(wgs->term_hwnd, WM_IGNORE_CLIP, false, 0);
}

static DWORD WINAPI clipboard_read_threadfunc(void *param)
{
    HWND hwnd = (HWND)param;
    HGLOBAL clipdata;

    if (OpenClipboard(NULL)) {
        if ((clipdata = GetClipboardData(CF_UNICODETEXT))) {
            SendMessage(hwnd, WM_GOT_CLIPDATA,
                        (WPARAM)true, (LPARAM)clipdata);
        } else if ((clipdata = GetClipboardData(CF_TEXT))) {
            SendMessage(hwnd, WM_GOT_CLIPDATA,
                        (WPARAM)false, (LPARAM)clipdata);
        }
        CloseClipboard();
    }

    return 0;
}

static void process_clipdata(WinGuiSeat *wgs, HGLOBAL clipdata, bool unicode)
{
    wchar_t *clipboard_contents = NULL;
    size_t clipboard_length = 0;

    if (unicode) {
        wchar_t *p = GlobalLock(clipdata);
        wchar_t *p2;

        if (p) {
            /* Unwilling to rely on Windows having wcslen() */
            for (p2 = p; *p2; p2++);
            clipboard_length = p2 - p;
            clipboard_contents = snewn(clipboard_length + 1, wchar_t);
            memcpy(clipboard_contents, p, clipboard_length * sizeof(wchar_t));
            clipboard_contents[clipboard_length] = L'\0';
            term_do_paste(wgs->term, clipboard_contents, clipboard_length);
        }
    } else {
        char *s = GlobalLock(clipdata);
        int i;

        if (s) {
            i = MultiByteToWideChar(CP_ACP, 0, s, strlen(s) + 1, 0, 0);
            clipboard_contents = snewn(i, wchar_t);
            MultiByteToWideChar(CP_ACP, 0, s, strlen(s) + 1,
                                clipboard_contents, i);
            clipboard_length = i - 1;
            clipboard_contents[clipboard_length] = L'\0';
            term_do_paste(wgs->term, clipboard_contents, clipboard_length);
        }
    }

    sfree(clipboard_contents);
}

static void wintw_clip_request_paste(TermWin *tw, int clipboard)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    assert(clipboard == CLIP_SYSTEM);

    /*
     * I always thought pasting was synchronous in Windows; the
     * clipboard access functions certainly _look_ synchronous,
     * unlike the X ones. But in fact it seems that in some
     * situations the contents of the clipboard might not be
     * immediately available, and the clipboard-reading functions
     * may block. This leads to trouble if the application
     * delivering the clipboard data has to get hold of it by -
     * for example - talking over a network connection which is
     * forwarded through this very PuTTY.
     *
     * Hence, we spawn a subthread to read the clipboard, and do
     * our paste when it's finished. The thread will send a
     * message back to our main window when it terminates, and
     * that tells us it's OK to paste.
     */
    DWORD in_threadid; /* required for Win9x */
    HANDLE hThread = CreateThread(NULL, 0, clipboard_read_threadfunc,
                                  wgs->term_hwnd, 0, &in_threadid);
    if (hThread)
        CloseHandle(hThread);          /* we don't need the thread handle */
}

/*
 * Print a modal (Really Bad) message box and perform a fatal exit.
 */
void modalfatalbox(const char *fmt, ...)
{
    va_list ap;
    char *message, *title;

    va_start(ap, fmt);
    message = dupvprintf(fmt, ap);
    va_end(ap);
    show_mouseptr(NULL, true);
    title = dupprintf("%s 致命错误", appname);
    cn_message_box(find_window_for_msgbox(), message, title,
               MB_SYSTEMMODAL | MB_ICONERROR | MB_OK);
    sfree(message);
    sfree(title);
    cleanup_exit(1);
}

/*
 * Print a message box and don't close the connection.
 */
void nonfatal(const char *fmt, ...)
{
    va_list ap;
    char *message, *title;

    va_start(ap, fmt);
    message = dupvprintf(fmt, ap);
    va_end(ap);
    show_mouseptr(NULL, true);
    title = dupprintf("%s 错误", appname);
    cn_message_box(find_window_for_msgbox(), message, title, MB_ICONERROR | MB_OK);
    sfree(message);
    sfree(title);
}

static bool flash_window_ex(WinGuiSeat *wgs, DWORD dwFlags,
                            UINT uCount, DWORD dwTimeout)
{
    if (p_FlashWindowEx) {
        FLASHWINFO fi;
        fi.cbSize = sizeof(fi);
        fi.hwnd = wgs->term_hwnd;
        fi.dwFlags = dwFlags;
        fi.uCount = uCount;
        fi.dwTimeout = dwTimeout;
        return (*p_FlashWindowEx)(&fi);
    }
    else
        return false; /* shrug */
}

/*
 * Timer for platforms where we must maintain window flashing manually
 * (e.g., Win95).
 */
static void flash_window_timer(void *vctx, unsigned long now)
{
    WinGuiSeat *wgs = (WinGuiSeat *)vctx;
    if (wgs->flashing && now == wgs->next_flash) {
        flash_window(wgs, 1);
    }
}

/*
 * Manage window caption / taskbar flashing, if enabled.
 * 0 = stop, 1 = maintain, 2 = start
 */
static void flash_window(WinGuiSeat *wgs, int mode)
{
    int beep_ind = conf_get_int(wgs->conf, CONF_beep_ind);
    if ((mode == 0) || (beep_ind == B_IND_DISABLED)) {
        /* stop */
        if (wgs->flashing) {
            wgs->flashing = false;
            if (p_FlashWindowEx)
                flash_window_ex(wgs, FLASHW_STOP, 0, 0);
            else
                FlashWindow(wgs->term_hwnd, false);
        }

    } else if (mode == 2) {
        /* start */
        if (!wgs->flashing) {
            wgs->flashing = true;
            if (p_FlashWindowEx) {
                /* For so-called "steady" mode, we use uCount=2, which
                 * seems to be the traditional number of flashes used
                 * by user notifications (e.g., by Explorer).
                 * uCount=0 appears to enable continuous flashing, per
                 * "flashing" mode, although I haven't seen this
                 * documented. */
                flash_window_ex(wgs, FLASHW_ALL | FLASHW_TIMER,
                                (beep_ind == B_IND_FLASH ? 0 : 2),
                                0 /* system cursor blink rate */);
                /* No need to schedule timer */
            } else {
                FlashWindow(wgs->term_hwnd, true);
                wgs->next_flash = schedule_timer(450, flash_window_timer, wgs);
            }
        }

    } else if ((mode == 1) && (beep_ind == B_IND_FLASH)) {
        /* maintain */
        if (wgs->flashing && !p_FlashWindowEx) {
            FlashWindow(wgs->term_hwnd, true);    /* toggle */
            wgs->next_flash = schedule_timer(450, flash_window_timer, wgs);
        }
    }
}

/*
 * Beep.
 */
static void wintw_bell(TermWin *tw, int mode)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (mode == BELL_DEFAULT) {
        /*
         * For MessageBeep style bells, we want to be careful of
         * timing, because they don't have the nice property of
         * PlaySound bells that each one cancels the previous
         * active one. So we limit the rate to one per 50ms or so.
         */
        long beepdiff;

        beepdiff = GetTickCount() - wgs->last_beep_time;
        if (beepdiff >= 0 && beepdiff < 50)
            return;
        MessageBeep(MB_OK);
        /*
         * The above MessageBeep call takes time, so we record the
         * time _after_ it finishes rather than before it starts.
         */
        wgs->last_beep_time = GetTickCount();
    } else if (mode == BELL_WAVEFILE) {
        Filename *bell_wavefile = conf_get_filename(
            wgs->conf, CONF_bell_wavefile);
        bool success = (
            p_PlaySoundW ? p_PlaySoundW(bell_wavefile->wpath, NULL,
                                        SND_ASYNC | SND_FILENAME) :
            p_PlaySoundA ? p_PlaySoundA(bell_wavefile->cpath, NULL,
                                        SND_ASYNC | SND_FILENAME) : false);
        if (!success) {
            char *buf, *otherbuf;
            show_mouseptr(wgs, true);
            buf = dupprintf(
                "无法播放声音文件\n%s\n使用默认声音代替",
                bell_wavefile->utf8path);
            otherbuf = dupprintf("%s 声音错误", appname);
            message_box(wgs->term_hwnd, buf, otherbuf,
                        MB_OK | MB_ICONEXCLAMATION, true, 0);
            sfree(buf);
            sfree(otherbuf);
            conf_set_int(wgs->conf, CONF_beep, BELL_DEFAULT);
        }
    } else if (mode == BELL_PCSPEAKER) {
        long beepdiff;

        beepdiff = GetTickCount() - wgs->last_beep_time;
        if (beepdiff >= 0 && beepdiff < 50)
            return;

        /*
         * We must beep in different ways depending on whether this
         * is a 95-series or NT-series OS.
         */
        if (osPlatformId == VER_PLATFORM_WIN32_NT)
            Beep(800, 100);
        else
            MessageBeep(-1);
        wgs->last_beep_time = GetTickCount();
    }
    /* Otherwise, either visual bell or disabled; do nothing here */
    if (!wgs->term->has_focus) {
        flash_window(wgs, 2);               /* start */
    }
}

/*
 * Minimise or restore the window in response to a server-side
 * request.
 */
static void wintw_set_minimised(TermWin *tw, bool minimised)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (IsIconic(wgs->term_hwnd)) {
        if (!minimised)
            ShowWindow(wgs->term_hwnd, SW_RESTORE);
    } else {
        if (minimised)
            ShowWindow(wgs->term_hwnd, SW_MINIMIZE);
    }
}

/*
 * Move the window in response to a server-side request.
 */
static void wintw_move(TermWin *tw, int x, int y)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    int resize_action = conf_get_int(wgs->conf, CONF_resize_action);
    if (resize_action == RESIZE_DISABLED ||
        resize_action == RESIZE_FONT ||
        IsZoomed(wgs->term_hwnd))
        return;

    SetWindowPos(wgs->term_hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

/*
 * Move the window to the top or bottom of the z-order in response
 * to a server-side request.
 */
static void wintw_set_zorder(TermWin *tw, bool top)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (conf_get_bool(wgs->conf, CONF_alwaysontop))
        return;                        /* ignore */
    SetWindowPos(wgs->term_hwnd, top ? HWND_TOP : HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE);
}

/*
 * Refresh the window in response to a server-side request.
 */
static void wintw_refresh(TermWin *tw)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    InvalidateRect(wgs->term_hwnd, NULL, true);
}

/*
 * Maximise or restore the window in response to a server-side
 * request.
 */
static void wintw_set_maximised(TermWin *tw, bool maximised)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (IsZoomed(wgs->term_hwnd)) {
        if (!maximised)
            ShowWindow(wgs->term_hwnd, SW_RESTORE);
    } else {
        if (maximised)
            ShowWindow(wgs->term_hwnd, SW_MAXIMIZE);
    }
}

/*
 * See if we're in full-screen mode.
 */
static bool is_full_screen(WinGuiSeat *wgs)
{
    if (!IsZoomed(wgs->term_hwnd))
        return false;
    if (GetWindowLongPtr(wgs->term_hwnd, GWL_STYLE) & WS_CAPTION)
        return false;
    return true;
}

/* Get a MONITORINFO structure for the nearest available monitor, if the
 * multimon API is available and returns success. Shared subroutine between
 * get_fullscreen_rect() and get_workingarea_rect(). */
static bool get_monitor_info(WinGuiSeat *wgs, MONITORINFO *mi)
{
#if defined(MONITOR_DEFAULTTONEAREST) && !defined(NO_MULTIMON)
    if (p_GetMonitorInfoA && p_MonitorFromWindow) {
        HMONITOR mon;
        mon = p_MonitorFromWindow(wgs->term_hwnd, MONITOR_DEFAULTTONEAREST);
        mi->cbSize = sizeof(*mi);
        p_GetMonitorInfoA(mon, mi);
        return true;
    }
#endif
    return false;
}


/* Get the rect/size of a full-screen window on the nearest available
 * monitor in multimon systems; default to something sensible if only
 * one monitor is present. */
static bool get_fullscreen_rect(WinGuiSeat *wgs, RECT *ss)
{
#if defined(MONITOR_DEFAULTTONEAREST) && !defined(NO_MULTIMON)
    MONITORINFO mi;
    if (get_monitor_info(wgs, &mi)) {
        /* structure copy */
        *ss = mi.rcMonitor;
        return true;
    }
#endif
/* could also use code like this:
        ss->left = ss->top = 0;
        ss->right = GetSystemMetrics(SM_CXSCREEN);
        ss->bottom = GetSystemMetrics(SM_CYSCREEN);
*/
    return GetClientRect(GetDesktopWindow(), ss);
}


/* Similar to get_fullscreen_rect, but retrieves the working area of the
 * monitor (minus the taskbar) instead of its full extent. */
static bool get_workingarea_rect(WinGuiSeat *wgs, RECT *ss)
{
#if defined(MONITOR_DEFAULTTONEAREST) && !defined(NO_MULTIMON)
    MONITORINFO mi;
    if (get_monitor_info(wgs, &mi)) {
        /* structure copy */
        *ss = mi.rcWork;
        return true;
    }
#endif
    /* Fallback is the same as get_monitor_rect, which is good _enough_:
     * if the window overlaps the taskbar, that's not too bad a failure. */
    return GetClientRect(GetDesktopWindow(), ss);
}


/*
 * Go full-screen. This should only be called when we are already
 * maximised.
 */
static void make_full_screen(WinGuiSeat *wgs)
{
    DWORD style;
    RECT ss;

    assert(IsZoomed(wgs->term_hwnd));

    if (is_full_screen(wgs))
        return;

    /* Remove the window furniture. */
    style = GetWindowLongPtr(wgs->term_hwnd, GWL_STYLE);
    style &= ~(WS_CAPTION | WS_BORDER | WS_THICKFRAME);
    if (conf_get_bool(wgs->conf, CONF_scrollbar_in_fullscreen))
        style |= WS_VSCROLL;
    else
        style &= ~WS_VSCROLL;
    SetWindowLongPtr(wgs->term_hwnd, GWL_STYLE, style);

    /* Resize ourselves to exactly cover the nearest monitor. */
    get_fullscreen_rect(wgs, &ss);
    SetWindowPos(wgs->term_hwnd, HWND_TOP, ss.left, ss.top,
                 ss.right - ss.left, ss.bottom - ss.top, SWP_FRAMECHANGED);

    /* We may have changed size as a result */

    reset_window(wgs, 0);

    /* Tick the menu item in the System and context menus. */
    {
        int i;
        for (i = 0; i < lenof(wgs->popup_menus); i++)
            CheckMenuItem(wgs->popup_menus[i].menu,
                          IDM_FULLSCREEN, MF_CHECKED);
    }
}

/*
 * Clear the full-screen attributes.
 */
static void clear_full_screen(WinGuiSeat *wgs)
{
    DWORD oldstyle, style;

    /* Reinstate the window furniture. */
    style = oldstyle = GetWindowLongPtr(wgs->term_hwnd, GWL_STYLE);
    style |= WS_CAPTION | WS_BORDER;
    if (conf_get_int(wgs->conf, CONF_resize_action) == RESIZE_DISABLED)
        style &= ~WS_THICKFRAME;
    else
        style |= WS_THICKFRAME;
    if (conf_get_bool(wgs->conf, CONF_scrollbar))
        style |= WS_VSCROLL;
    else
        style &= ~WS_VSCROLL;
    if (style != oldstyle) {
        SetWindowLongPtr(wgs->term_hwnd, GWL_STYLE, style);
        SetWindowPos(wgs->term_hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_FRAMECHANGED);
    }

    /* Untick the menu item in the System and context menus. */
    {
        int i;
        for (i = 0; i < lenof(wgs->popup_menus); i++)
            CheckMenuItem(wgs->popup_menus[i].menu,
                          IDM_FULLSCREEN, MF_UNCHECKED);
    }
}

/*
 * Toggle full-screen mode.
 */
static void flip_full_screen(WinGuiSeat *wgs)
{
    if (is_full_screen(wgs)) {
        ShowWindow(wgs->term_hwnd, SW_RESTORE);
    } else if (IsZoomed(wgs->term_hwnd)) {
        make_full_screen(wgs);
    } else {
        SendMessage(wgs->term_hwnd, WM_FULLSCR_ON_MAX, 0, 0);
        ShowWindow(wgs->term_hwnd, SW_MAXIMIZE);
    }
}

static size_t win_seat_output(Seat *seat, SeatOutputType type,
                              const void *data, size_t len)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    return term_data(wgs->term, data, len);
}

static void wintw_unthrottle(TermWin *tw, size_t bufsize)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (wgs->backend)
        backend_unthrottle(wgs->backend, bufsize);
}

static bool win_seat_eof(Seat *seat)
{
    return true;   /* do respond to incoming EOF with outgoing */
}

static SeatPromptResult win_seat_get_userpass_input(Seat *seat, prompts_t *p)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    SeatPromptResult spr;

    /*
     * cn: 标题栏「正在连接...」→「（在线）」的切换点（2026-11-10）。
     *
     * 原先只在 win_seat_notify_session_started 里切，而那个通知由
     * mainchan_open_confirmation 在服务端确认主会话通道时才发出 ——
     * 认证早就过了、pty 与 shell 请求都发出去了。结果就是密码提示
     * 已经打在屏幕上，标题还写着「正在连接...」，看着像卡住了。
     *
     * 主人要求：只要能输入就算连上了。登录凭据提示（用户名 / 密码 /
     * 密钥口令 / 键盘交互）正是「握手完成、只等用户敲字」的时刻，
     * 所以在这里切。这是所有登录提示的唯一出口，-pw 与 Pageant
     * 免交互路径也会经过（cmdline_get_passwd_input 直接给出答案）。
     *
     * 判据 title_hostname：它在 start_backend 里 backend_init 返回
     * 之后才赋值。SSH 跳板代理自己的认证提示发生在 backend_init
     * 内部（proxy_connect 阶段），此时它还是 NULL —— 靠这一条把
     * 代理认证排除在外，不会把「跳板还没连上」误显示成在线。
     *
     * title_switched_online 保证只切一次：密码输错重试、多轮键盘
     * 交互都会反复进这个函数，重复设标题没有意义。
     */
    if (wgs->term && wgs->title_hostname && !wgs->title_switched_online) {
        wgs->title_switched_online = true;
        term_setup_window_titles(wgs->term, wgs->title_hostname,
                                 wgs->title_port);
    }

    spr = cmdline_get_passwd_input(p, &wgs->cmdline_get_passwd_state, true);
    if (spr.kind == SPRK_INCOMPLETE)
        spr = term_get_userpass_input(wgs->term, p);
    return spr;
}

static void win_seat_set_trust_status(Seat *seat, bool trusted)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    term_set_trust_status(wgs->term, trusted);
}

static bool win_seat_can_set_trust_status(Seat *seat)
{
    return true;
}

static bool win_seat_get_cursor_position(Seat *seat, int *x, int *y)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    term_get_cursor_position(wgs->term, x, y);
    return true;
}

static bool win_seat_get_window_pixel_size(Seat *seat, int *x, int *y)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    RECT r;
    GetWindowRect(wgs->term_hwnd, &r);
    *x = r.right - r.left;
    *y = r.bottom - r.top;
    return true;
}
