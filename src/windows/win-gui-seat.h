/*
 * Main state structure for an instance of the Windows PuTTY front
 * end, containing all the PuTTY objects and all the Windows API
 * resources like the window handle.
 */

typedef struct WinGuiSeat WinGuiSeat;

/*
 * cn: 轻提示条。WinGuiSeat 内嵌了一个 CnToast，这里直接带上定义，
 * 免得每个包含本文件的源文件都要额外写一行（四个文件都用到）。
 */
#include "cn-toast.h"

struct PopupMenu {
    HMENU menu;
};
enum { SYSMENU, CTXMENU };             /* indices into popup_menus field */

#define FONT_NORMAL 0
#define FONT_BOLD 1
#define FONT_UNDERLINE 2
#define FONT_BOLDUND 3
#define FONT_WIDE       0x04
#define FONT_HIGH       0x08
#define FONT_NARROW     0x10

#define FONT_OEM        0x20
#define FONT_OEMBOLD    0x21
#define FONT_OEMUND     0x22
#define FONT_OEMBOLDUND 0x23

#define FONT_MAXNO      0x40
#define FONT_SHIFT      5

enum BoldMode {
    BOLD_NONE, BOLD_SHADOW, BOLD_FONT
};
enum UnderlineMode {
    UND_LINE, UND_FONT
};

struct _dpi_info {
    POINT cur_dpi;
    RECT new_wnd_rect;
};

/*
 * Against the future possibility of having more than one of these
 * in a process (and the current possibility of having zero), we
 * keep a linked list of all live WinGuiSeats, so that cleanups
 * can be done to any that exist.
 */
struct WinGuiSeatListNode {
    struct WinGuiSeatListNode *next, *prev;
};
extern struct WinGuiSeatListNode wgslisthead; /* static end pointer */

struct WinGuiSeat {
    struct WinGuiSeatListNode wgslistnode;

    Seat seat;
    TermWin termwin;
    LogPolicy logpolicy;

    HWND term_hwnd;

    /*
     * cn: 离线变暗覆盖层。会话断开后盖在终端客户区上的黑色分层子
     * 窗口，用整体 alpha 把界面压暗一档；重连成功后隐藏恢复。
     * dimmed 记录逻辑状态，WM_SIZE 时据此决定要不要同步覆盖层尺寸。
     */
    HWND dim_hwnd;
    bool dimmed;

    /*
     * The IME context this window had before we detached it, so the
     * terminal window can be kept in plain-ASCII input mode and the
     * context restored when the window is destroyed.
     */
    HANDLE imc;

    int extra_width, extra_height;
    int font_width, font_height;
    bool font_dualwidth, font_varpitch;
    int offset_width, offset_height;
    bool was_zoomed;
    int prev_rows, prev_cols; // FIXME I don't think these are even used

    HBITMAP caretbm;
    int caret_x, caret_y;

    int kbd_codepage;

    Ldisc *ldisc;
    Backend *backend;

    cmdline_get_passwd_input_state cmdline_get_passwd_state;

    struct unicode_data ucsdata;
    bool session_closed;
    bool reconfiguring;

    const SessionSpecial *specials;
    HMENU specials_menu;
    int n_specials;

    struct PopupMenu popup_menus[2];
    HMENU savedsess_menu;
    HMENU menubar;
    HMENU menu_session;
    HMENU menu_func;
    /* cn: 「会话日志」子菜单（开始/停止记录日志） */
    HMENU menu_log;

    Conf *conf;
    LogContext *logctx;
    Terminal *term;

    int cursor_type;
    int vtmode;

    HFONT fonts[FONT_MAXNO];
    LOGFONT lfont;
    bool fontflag[FONT_MAXNO];
    enum BoldMode bold_font_mode;

    bool bold_colours;
    enum UnderlineMode und_mode;
    int descent, font_strikethrough_y;

    COLORREF colours[OSC4_NCOLOURS];
    HPALETTE pal;
    LPLOGPALETTE logpal;
    bool tried_pal;
    COLORREF colorref_modifier;

    struct _dpi_info dpi_info;

    int dbltime, lasttime, lastact;
    Mouse_Button lastbtn;

    bool send_raw_mouse;
    int wheel_accumulator;

    bool pointer_indicates_raw_mouse;

    BusyStatus busy_status;

    wchar_t *window_name, *icon_name;

    /*
     * cn: 标题栏三态所需参数。start_backend 从 backend_init 拿到
     * realhost 时缓存，握手完成后由 notify_session_started 使用。
     */
    char *title_hostname;       /* 在线标题用主机名（realhost） */
    int title_port;             /* 在线标题用端口（串口为 0） */
    /*
     * cn: 标题是否已经切到「（在线）」。首次登录提示（用户名/密码/
     * 密钥口令）出现即切，见 win_seat_get_userpass_input 里的说明；
     * 用来保证只切一次，且后续密码重试不会重复设置。
     */
    bool title_switched_online;
    /*
     * cn: 会话窗口的轻提示条。菜单里的「重启会话 / 开始记录日志 /
     * 停止记录日志」执行后弹一条即时确认，与文件传输窗口共用
     * cn-toast.c 那套实现。
     */
    CnToast toast;

    int alt_numberpad_accumulator;
    int compose_state;
    int compose_char;
    WPARAM compose_keycode;

    HDC wintw_hdc;

    bool resizing;
    bool need_backend_resize;
    /*
     * 系统关闭「拖动时显示窗口内容」(SPI_GETDRAGFULLWINDOWS == 0) 时，
     * 拖动边框期间 Windows 只画虚线轮廓、窗口尺寸不变，也就不会发
     * WM_SIZE，挂在 WM_SIZE 上的实时重排便没有触发点。
     *
     * 此标志记录「本次拖动期间我们临时把该开关打开了」，拖动结束时
     * 据此恢复用户原本的设置。为 false 表示用户本来就开着，无需恢复。
     */
    bool outline_resize;

    long next_flash;
    bool flashing;

    long last_beep_time;

    bool ignore_clip;
    bool fullscr_on_max;
    bool processed_resize;
    bool in_scrollbar_loop;
    UINT last_mousemove;
    WPARAM last_wm_mousemove_wParam, last_wm_ncmousemove_wParam;
    LPARAM last_wm_mousemove_lParam, last_wm_ncmousemove_lParam;
    wchar_t pending_surrogate;
};

extern const LogPolicyVtable win_gui_logpolicy_vt; /* in dialog.c */

static inline void wgs_link(WinGuiSeat *wgs)
{
    wgs->wgslistnode.prev = wgslisthead.prev;
    wgs->wgslistnode.next = &wgslisthead;
    wgs->wgslistnode.prev->next = &wgs->wgslistnode;
    wgs->wgslistnode.next->prev = &wgs->wgslistnode;
}

static inline void wgs_unlink(WinGuiSeat *wgs)
{
    wgs->wgslistnode.prev->next = wgs->wgslistnode.next;
    wgs->wgslistnode.next->prev = wgs->wgslistnode.prev;
}
