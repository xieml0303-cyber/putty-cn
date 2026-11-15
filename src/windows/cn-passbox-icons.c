/*
 * cn: 密码框内置图标按钮（清除 / 明文切换）。
 *
 * 两个图标都是自绘的 Edit 子窗口，用 WM_PAINT 画线条，不依赖图标资源。
 * 这样不必往 exe 里塞 bmp，也不受高 DPI 下位图缩放糊掉的影响。
 *
 * 为什么要挂在 Edit 里面而不是排成一列按钮：
 *   - 「显」按钮独占一列 9%，密码框被压到 35%，长口令看不全；
 *   - 清除和显示切换都只对这一个输入框生效，放框内是通用做法。
 *
 * 两个坑记在这：
 *   1. 系统 Edit 类没有 WS_CLIPCHILDREN，父窗口重绘会盖掉子窗口。
 *      装上图标时给 passbox 补这个样式，否则图标一闪就没了。
 *   2. SetWindowTextW 不会发 EN_CHANGE，而 config_pass_handler 靠它
 *      同步 cmdline 口令槽位。清空后必须手动补一条，不然会拿旧口令
 *      去登录 —— 这是实打实会连错的地方。
 */

#include <windows.h>
#include <commctrl.h>
#include <stdbool.h>
#include <string.h>

#include "cn-passbox-icons.h"

#define CN_ICON_CLASS   L"CnPassIconBtn"

/* 挂在图标窗口上的属性 */
#define CN_ICON_KIND    L"cn_pass_kind"
#define CN_ICON_OWNER   L"cn_pass_owner"
#define CN_ICON_HOT     L"cn_pass_hot"
#define CN_ICON_TRACK   L"cn_pass_track"

/* 挂在密码框上的属性：两个图标的窗口句柄 */
#define CN_PASSBOX_EYE  L"cn_passbox_eye"
#define CN_PASSBOX_CLR  L"cn_passbox_clr"

/* 挂在密码框上的属性：是否已经装过尺寸变化的子类 */
#define CN_PASSBOX_SUBCLASS L"cn_passbox_sub"
#define CN_PASSBOX_SUB_ID   0xC0DEu

enum { CN_KIND_CLEAR = 1, CN_KIND_EYE = 2 };

/* 诊断面包屑，定义在 cn-crash-trace.c；这里只为定位临时声明。 */
extern void cn_trace(const char *fmt, ...);

/*
 * 回调只有一份：配置框里只可能有一个密码框，全局静态足够，
 * 省得为每个图标窗口单独分配一块钩子内存。
 */
static cn_passbox_eye_fn cn_eye_fn;
static void *cn_eye_ctx;
static bool cn_icon_class_ready;

static void cn_icon_layout(HWND passbox);

/*
 * 画图标。
 *
 * 配色：常态灰、悬停时用系统高亮色。背景填 COLOR_WINDOW —— Edit 客户区
 * 是白的，不填会露出父窗口的灰底，看着像贴了块补丁。
 */
static void cn_icon_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC hdc;
    RECT rc;
    HBRUSH bg;
    HPEN pen;
    HGDIOBJ oldpen, oldbrush;
    COLORREF fg;
    int w, h, kind, x0, y0, x1, y1, cx, cy, r;
    bool hot, masked;

    hdc = BeginPaint(hwnd, &ps);
    GetClientRect(hwnd, &rc);

    w = rc.right - rc.left;
    h = rc.bottom - rc.top;
    kind = (int)(INT_PTR)GetPropW(hwnd, CN_ICON_KIND);
    hot = GetPropW(hwnd, CN_ICON_HOT) != NULL;

    bg = CreateSolidBrush(GetSysColor(COLOR_WINDOW));
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    if (w <= 4 || h <= 4) {
        EndPaint(hwnd, &ps);
        return;
    }

    fg = hot ? GetSysColor(COLOR_HOTLIGHT) : RGB(120, 120, 120);
    /*
     * 大图标上 1px 线太虚，看着像没画完；16px 以上统一用 2px 描边。
     */
    pen = CreatePen(PS_SOLID, (w >= 16) ? 2 : 1, fg);
    oldpen = SelectObject(hdc, pen);
    oldbrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));

    /* 图形四周各留 1/8，小图标才不会顶到边。 */
    x0 = w / 8;
    y0 = h / 8;
    x1 = w - 1 - x0;
    y1 = h - 1 - y0;
    cx = (x0 + x1) / 2;
    cy = (y0 + y1) / 2;

    if (kind == CN_KIND_CLEAR) {
        MoveToEx(hdc, x0, y0, NULL);
        LineTo(hdc, x1, y1);
        MoveToEx(hdc, x1, y0, NULL);
        LineTo(hdc, x0, y1);
    } else {
        /*
         * 眼睛：上下两条三次贝塞尔弧。控制点取 1/3 与 2/3 处，弧顶压到
         * 上下边 —— 比纯椭圆更像眼形，也不至于画出圆角矩形。
         */
        POINT pts[7];

        pts[0].x = x0;              pts[0].y = cy;
        pts[1].x = x0 + (x1 - x0) / 3; pts[1].y = y0;
        pts[2].x = x0 + 2 * (x1 - x0) / 3; pts[2].y = y0;
        pts[3].x = x1;              pts[3].y = cy;
        pts[4].x = x0 + 2 * (x1 - x0) / 3; pts[4].y = y1;
        pts[5].x = x0 + (x1 - x0) / 3; pts[5].y = y1;
        pts[6].x = x0;              pts[6].y = cy;
        PolyBezier(hdc, pts, 7);

        /* 瞳孔 */
        r = (x1 - x0) / 6;
        if (r < 1)
            r = 1;
        {
            HBRUSH fb = CreateSolidBrush(fg);
            HGDIOBJ ob = SelectObject(hdc, fb);
            Ellipse(hdc, cx - r, cy - r, cx + r + 1, cy + r + 1);
            SelectObject(hdc, ob);
            DeleteObject(fb);
        }

        /*
         * 掩码态加一道斜杠，表示「点一下就能看见」；明文态不画，
         * 一眼能分出当前状态，省掉「显 / 隐」这种要读字才知道的文案。
         */
        masked = SendMessageW((HWND)GetPropW(hwnd, CN_ICON_OWNER),
                              EM_GETPASSWORDCHAR, 0, 0) != 0;
        if (masked) {
            MoveToEx(hdc, x0, y1, NULL);
            LineTo(hdc, x1, y0);
        }
    }

    SelectObject(hdc, oldbrush);
    SelectObject(hdc, oldpen);
    DeleteObject(pen);
    EndPaint(hwnd, &ps);
}

/* 点击后的动作：清空口令，或切明文/掩码。 */
static void cn_icon_activate(HWND hwnd)
{
    int kind = (int)(INT_PTR)GetPropW(hwnd, CN_ICON_KIND);
    HWND owner = (HWND)GetPropW(hwnd, CN_ICON_OWNER);

    cn_trace("PB activate kind=%d owner=%p", kind, (void *)owner);

    if (!owner || !IsWindow(owner))
        return;

    /* 点完把焦点还给输入框，光标留在原处。 */
    SetFocus(owner);

    if (kind == CN_KIND_CLEAR) {
        SetWindowTextW(owner, L"");
        cn_trace("PB clear: len now=%d", GetWindowTextLengthW(owner));
        SendMessageW(GetParent(owner), WM_COMMAND,
                     MAKEWPARAM(GetDlgCtrlID(owner), EN_CHANGE),
                     (LPARAM)owner);
        cn_trace("PB clear: len after notify=%d", GetWindowTextLengthW(owner));
    } else {
        if (cn_eye_fn)
            cn_eye_fn(cn_eye_ctx);
        /* 切换后斜杠的有无变了，重画一次。 */
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

static LRESULT CALLBACK cn_icon_wndproc(HWND hwnd, UINT msg,
                                        WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
      case WM_ERASEBKGND:
        /* 背景在 WM_PAINT 里一次填掉，这里返回 1 防闪烁。 */
        return 1;

      case WM_PAINT:
        cn_icon_paint(hwnd);
        return 0;

      case WM_MOUSEMOVE:
        if (!GetPropW(hwnd, CN_ICON_TRACK)) {
            TRACKMOUSEEVENT tme;
            memset(&tme, 0, sizeof(tme));
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            SetPropW(hwnd, CN_ICON_TRACK, (HANDLE)1);
        }
        if (!GetPropW(hwnd, CN_ICON_HOT)) {
            SetPropW(hwnd, CN_ICON_HOT, (HANDLE)1);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

      case WM_MOUSELEAVE:
        RemovePropW(hwnd, CN_ICON_TRACK);
        if (GetPropW(hwnd, CN_ICON_HOT)) {
            RemovePropW(hwnd, CN_ICON_HOT);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

      case WM_SETCURSOR:
        SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
        return TRUE;

      case WM_LBUTTONDOWN:
        /*
         * 按下即生效，不做 capture。这两个动作没有拖拽语义，
         * 少一层状态机就少一处出错的地方。
         */
        cn_icon_activate(hwnd);
        return 0;

      case WM_NCDESTROY:
        RemovePropW(hwnd, CN_ICON_KIND);
        RemovePropW(hwnd, CN_ICON_OWNER);
        RemovePropW(hwnd, CN_ICON_HOT);
        RemovePropW(hwnd, CN_ICON_TRACK);
        break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void cn_icon_ensure_class(void)
{
    WNDCLASSW wc;

    if (cn_icon_class_ready)
        return;

    memset(&wc, 0, sizeof(wc));
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = cn_icon_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_HAND);
    wc.lpszClassName = CN_ICON_CLASS;
    RegisterClassW(&wc);

    cn_icon_class_ready = true;
}

/*
 * 子类化密码框，尺寸一变就重排图标。
 *
 * 为什么非挂不可：sync 第一次被调时密码框还没被布局成最终高度（配置框
 * 是先建控件再统一 resize），那时算出来的图标只有 7x7，之后就再没人
 * 通知它重算了 —— 图标小得跟芝麻一样钉在角落。挂上 WM_SIZE 才有机会
 * 按真实高度重算。
 */
static LRESULT CALLBACK cn_passbox_subproc(HWND hwnd, UINT msg,
                                           WPARAM wParam, LPARAM lParam,
                                           UINT_PTR idSubclass,
                                           DWORD_PTR refData)
{
    switch (msg) {
      case WM_SIZE:
      case WM_WINDOWPOSCHANGED:
        cn_trace("PB sub msg=0x%x", (unsigned)msg);
        cn_icon_layout(hwnd);
        break;
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

/*
 * 摆位：图标靠 Edit 客户区右侧竖排居中，两个图标之间留 1px。
 * 尺寸跟着 Edit 高度走，这样不同 DPI / 不同字体下都不会错位。
 */
static void cn_icon_layout(HWND passbox)
{
    RECT rc;
    HWND eye, clr;
    int h, sz, y, right, margin, gap;

    if (!passbox || !IsWindow(passbox))
        return;

    eye = (HWND)GetPropW(passbox, CN_PASSBOX_EYE);
    clr = (HWND)GetPropW(passbox, CN_PASSBOX_CLR);

    GetClientRect(passbox, &rc);
    h = rc.bottom - rc.top;

    /*
     * 图标大小跟着框高走：上下各留 4px。上限 24 —— 再大就盖住输入区，
     * 下限 10 —— 再小笔画就糊成墨点（早先 clamp 到 16，高 DPI 下看着
     * 跟芝麻一样，主人已经嫌弃过一轮）。
     */
    sz = h - 8;
    if (sz < 10)
        sz = 10;
    if (sz > 24)
        sz = 24;

    /* 两颗之间留 8px，别挤在一起看着像一个怪图标。 */
    gap = 8;

    y = rc.top + (h - sz) / 2;
    right = rc.right - 4;

    if (eye && IsWindow(eye))
        MoveWindow(eye, right - sz, y, sz, sz, TRUE);
    if (clr && IsWindow(clr))
        MoveWindow(clr, right - sz * 2 - gap, y, sz, sz, TRUE);

    /*
     * 右边距让出两个图标的宽度加空隙，文字到那儿就折，不会钻到图标
     * 底下被盖住。EM_SETMARGINS 只报 EC_RIGHTMARGIN，左边距保持默认。
     */
    margin = sz * 2 + gap + 8;
    SendMessageW(passbox, EM_SETMARGINS, EC_RIGHTMARGIN,
                 (LPARAM)MAKELONG(0, margin));

    cn_trace("PB layout client=%dx%d sz=%d eye=%d..%d",
             rc.right - rc.left, h, sz, right - sz, right);
}

void cn_passbox_icons_sync(HWND passbox,
                           cn_passbox_eye_fn eyetoggle, void *ctx)
{
    HWND eye, clr;
    LONG_PTR style;

    if (!passbox || !IsWindow(passbox))
        return;

    cn_icon_ensure_class();

    cn_eye_fn = eyetoggle;
    cn_eye_ctx = ctx;

    /*
     * 坑 1：系统 Edit 类不带 WS_CLIPCHILDREN，父窗口重绘会盖掉子窗口。
     * 补上，并用 SWP_FRAMECHANGED 让新样式立刻生效。
     */
    style = GetWindowLongPtrW(passbox, GWL_STYLE);
    if (!(style & WS_CLIPCHILDREN)) {
        SetWindowLongPtrW(passbox, GWL_STYLE, style | WS_CLIPCHILDREN);
        SetWindowPos(passbox, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    eye = (HWND)GetPropW(passbox, CN_PASSBOX_EYE);
    if (eye && !IsWindow(eye))
        eye = NULL;
    if (!eye) {
        eye = CreateWindowExW(0, CN_ICON_CLASS, L"", WS_CHILD | WS_VISIBLE,
                              0, 0, 10, 10, passbox, NULL,
                              GetModuleHandleW(NULL), NULL);
        if (eye) {
            SetPropW(eye, CN_ICON_KIND, (HANDLE)(INT_PTR)CN_KIND_EYE);
            SetPropW(eye, CN_ICON_OWNER, (HANDLE)passbox);
            SetPropW(passbox, CN_PASSBOX_EYE, (HANDLE)eye);
        }
    }

    clr = (HWND)GetPropW(passbox, CN_PASSBOX_CLR);
    if (clr && !IsWindow(clr))
        clr = NULL;
    if (!clr) {
        clr = CreateWindowExW(0, CN_ICON_CLASS, L"", WS_CHILD | WS_VISIBLE,
                              0, 0, 10, 10, passbox, NULL,
                              GetModuleHandleW(NULL), NULL);
        if (clr) {
            SetPropW(clr, CN_ICON_KIND, (HANDLE)(INT_PTR)CN_KIND_CLEAR);
            SetPropW(clr, CN_ICON_OWNER, (HANDLE)passbox);
            SetPropW(passbox, CN_PASSBOX_CLR, (HANDLE)clr);
        }
    }

    /* 属性标记：子类只装一次，sync 可能被反复调用。 */
    if (!GetPropW(passbox, CN_PASSBOX_SUBCLASS)) {
        if (SetWindowSubclass(passbox, cn_passbox_subproc,
                              CN_PASSBOX_SUB_ID, 0))
            SetPropW(passbox, CN_PASSBOX_SUBCLASS, (HANDLE)1);
    }

    cn_icon_layout(passbox);

    /* 图标是新画的，眼睛斜杠状态得按当前掩码态重新算一次。 */
    if (eye)
        InvalidateRect(eye, NULL, TRUE);
}

void cn_passbox_icons_clear(HWND passbox)
{
    HWND eye, clr;

    if (!passbox || !IsWindow(passbox))
        return;

    eye = (HWND)GetPropW(passbox, CN_PASSBOX_EYE);
    clr = (HWND)GetPropW(passbox, CN_PASSBOX_CLR);

    if (GetPropW(passbox, CN_PASSBOX_SUBCLASS)) {
        RemoveWindowSubclass(passbox, cn_passbox_subproc, CN_PASSBOX_SUB_ID);
        RemovePropW(passbox, CN_PASSBOX_SUBCLASS);
    }

    RemovePropW(passbox, CN_PASSBOX_EYE);
    RemovePropW(passbox, CN_PASSBOX_CLR);

    if (eye && IsWindow(eye))
        DestroyWindow(eye);
    if (clr && IsWindow(clr))
        DestroyWindow(clr);
}
