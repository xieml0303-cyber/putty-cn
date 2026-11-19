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

/*
 * cn: 挂在图标父窗口上，指向真正存文本的控件。
 * 纯 Edit 时就是它自己；combobox 时图标挂在 combo 顶层（好贴到最右），
 * 文本控件是它的内部 Edit（EM_SETMARGINS 要发给它）。
 */
#define CN_ICON_TEXTEDIT L"cn_icon_textedit"

/* 挂在密码框上的属性：两个图标的窗口句柄 */
#define CN_PASSBOX_EYE  L"cn_passbox_eye"
#define CN_PASSBOX_CLR  L"cn_passbox_clr"

/*
 * cn: 挂在 Edit（图标 owner）上的回调。
 *
 * 早先只有密码框一个，回调存全局静态就够。现在主机名/端口/用户名三
 * 个输入框都要装清除按钮，回调必须按 Edit 分开存 —— 否则点哪个框
 * 都会跑去清密码。
 */
#define CN_EDIT_ONCLEAR L"cn_edit_onclear"
#define CN_EDIT_EYEFN   L"cn_edit_eyefn"
#define CN_EDIT_CTX     L"cn_edit_ctx"

/* 挂在密码框上的属性：是否已经装过尺寸变化的子类 */
#define CN_PASSBOX_SUBCLASS L"cn_passbox_sub"
#define CN_PASSBOX_SUB_ID   0xC0DEu

enum { CN_KIND_CLEAR = 1, CN_KIND_EYE = 2 };

/* 诊断面包屑，定义在 cn-crash-trace.c；这里只为定位临时声明。 */
extern void cn_trace(const char *fmt, ...);

static bool cn_icon_class_ready;

static void cn_icon_layout(HWND passbox);

/*
 * 画图标的核心：往给定 HDC 上画，调用方决定 DC 来源（WM_PAINT 的
 * BeginPaint，或创建/切页后用 GetDC 同步画一次）。
 *
 * 配色：常态灰、悬停时用系统高亮色。背景填 COLOR_WINDOW —— Edit 客户区
 * 是白的，不填会露出父窗口的灰底，看着像贴了块补丁。
 */
static void cn_icon_draw(HWND hwnd, HDC hdc)
{
    RECT rc;
    HBRUSH bg;
    HPEN pen;
    HGDIOBJ oldpen, oldbrush;
    COLORREF fg;
    int w, h, kind, x0, y0, x1, y1, cx, cy, r;
    bool hot, masked;

    GetClientRect(hwnd, &rc);

    w = rc.right - rc.left;
    h = rc.bottom - rc.top;
    kind = (int)(INT_PTR)GetPropW(hwnd, CN_ICON_KIND);
    hot = GetPropW(hwnd, CN_ICON_HOT) != NULL;

    bg = CreateSolidBrush(GetSysColor(COLOR_WINDOW));
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    if (w <= 4 || h <= 4)
        return;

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
}

/*
 * WM_PAINT 走 BeginPaint 拿 DC。
 *
 * 早期这里还有一条"绘制完成"的早退分支（w<=4||h<=4 时 EndPaint 返回），
 * 抽函数后统一收口到 WndProc 的 EndPaint，避免两条路径各管各的。
 */
static void cn_icon_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);

    cn_icon_draw(hwnd, hdc);

    EndPaint(hwnd, &ps);
}

/*
 * 同步绘制：GetDC 直接画，不等 WM_PAINT。
 *
 * 为什么需要：切页时面板在 WM_SETREDRAW=false 下销毁重建，新图标子窗口
 * 创建时的 WM_PAINT 会被父窗口的红绘状态吞掉；事后 InvalidateRect 又因
 * 父窗口带 WS_CLIPCHILDREN 而跳过子窗口区域。结果图标停在灰底没笔画，
 * 表现就是「会话→终端→会话」后几颗叉全变灰块。
 *
 * 创建后、layout 后各同步画一次，彻底脱离对 WM_PAINT 时机的依赖。
 */
static void cn_icon_sync_draw(HWND hwnd)
{
    HDC hdc;

    if (!hwnd || !IsWindow(hwnd))
        return;
    hdc = GetDC(hwnd);
    if (!hdc)
        return;
    cn_icon_draw(hwnd, hdc);
    ReleaseDC(hwnd, hdc);
}

/* 点击后的动作：调挂在输入框上的回调，具体清空/切明文由调用方决定。 */
static void cn_icon_activate(HWND hwnd)
{
    int kind = (int)(INT_PTR)GetPropW(hwnd, CN_ICON_KIND);
    HWND owner = (HWND)GetPropW(hwnd, CN_ICON_OWNER);
    void *ctx;

    cn_trace("PB activate kind=%d owner=%p", kind, (void *)owner);

    if (!owner || !IsWindow(owner))
        return;

    /* 点完把焦点还给输入框，光标留在原处。 */
    SetFocus(owner);
    ctx = GetPropW(owner, CN_EDIT_CTX);

    if (kind == CN_KIND_CLEAR) {
        cn_clear_fn on_clear = (cn_clear_fn)GetPropW(owner, CN_EDIT_ONCLEAR);
        if (on_clear)
            on_clear(owner, ctx);
    } else {
        cn_passbox_eye_fn eyefn =
            (cn_passbox_eye_fn)GetPropW(owner, CN_EDIT_EYEFN);
        if (eyefn)
            eyefn(ctx);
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
 * 摆位：图标靠父窗口客户区右侧竖排居中，尺寸跟着高度走。
 *
 * 纯 Edit：父窗口就是文本控件，叉贴它右缘。
 * combobox：父窗口是 combo 顶层，叉贴 combo 最右侧 —— 那里网络模式下
 * 是盖掉箭头后的空白区，主人要求叉就在框的最右。串口模式箭头真显示时
 * 退回箭头左侧，不挡下拉。
 */
static void cn_icon_layout(HWND parent)
{
    RECT rc;
    HWND eye, clr, textedit;
    int h, sz, y, x_clr, margin, gap;
    bool combo;

    if (!parent || !IsWindow(parent))
        return;

    eye = (HWND)GetPropW(parent, CN_PASSBOX_EYE);
    clr = (HWND)GetPropW(parent, CN_PASSBOX_CLR);
    if (eye && !IsWindow(eye))
        eye = NULL;
    if (clr && !IsWindow(clr))
        clr = NULL;

    textedit = (HWND)GetPropW(parent, CN_ICON_TEXTEDIT);
    if (!textedit || !IsWindow(textedit))
        textedit = parent;
    combo = (textedit != parent);

    GetClientRect(parent, &rc);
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

    y = (h - sz) / 2;

    /*
     * 默认贴父窗口最右，留 4px 呼吸。
     * combo 且下拉列表非空（串口模式，箭头还活着）时，叉退到箭头区左沿
     * 的外侧，别把真在显示的箭头挡了。CB_GETCOUNT 是纯查询，不会触发
     * dialog.c 里那个防递归坑。
     */
    x_clr = rc.right - sz - 4;
    if (combo && SendMessageW(parent, CB_GETCOUNT, 0, 0) > 0) {
        COMBOBOXINFO cbi;
        memset(&cbi, 0, sizeof(cbi));
        cbi.cbSize = sizeof(cbi);
        if (GetComboBoxInfo(parent, &cbi))
            x_clr = cbi.rcButton.left - sz - 2;
    }

    /* 眼睛永远贴最右，叉在它左边（密码框两颗都在同一个 Edit 里）。 */
    if (eye)
        MoveWindow(eye, rc.right - sz - 4, y, sz, sz, TRUE);
    if (clr)
        MoveWindow(clr, x_clr - (eye ? sz + gap : 0), y, sz, sz, TRUE);

    /*
     * 右边距让出实际图标占用的宽度加空隙，文字到那儿就折，不会钻到
     * 图标底下被盖住。EM_SETMARGINS 只报 EC_RIGHTMARGIN，左边距保持默认。
     * combo 要发给内部 Edit（父窗口收不到），纯 Edit 发给自身。
     */
    margin = sz + 8;                       /* 最右那颗 */
    if (eye && clr)
        margin = sz * 2 + gap + 8;         /* 两颗都装 */
    SendMessageW(textedit, EM_SETMARGINS, EC_RIGHTMARGIN,
                 (LPARAM)MAKELONG(0, margin));

    /*
     * cn: 尺寸/位置定完后立即同步绘制。
     * MoveWindow(...,TRUE) 会擦掉图标旧内容，而它触发的 WM_PAINT 在切页
     * 期间会被父窗口的 WM_SETREDRAW=false 吞掉 —— 图标就停在灰底。
     * 这里在每次 layout 末尾（含 WM_SIZE / WM_WINDOWPOSCHANGED）都同步
     * 画一次，保证任何尺寸变化后笔画都在。
     */
    if (eye)
        cn_icon_sync_draw(eye);
    if (clr)
        cn_icon_sync_draw(clr);

    cn_trace("PB layout client=%dx%d sz=%d clr=%d..%d combo=%d",
             rc.right - rc.left, h, sz, x_clr, x_clr + sz, (int)combo);
}

/*
 * 密码框默认清空动作：清 Edit 文本 + 补发 EN_CHANGE。
 *
 * 记忆里那条坑还成立：SetWindowTextW 不发 EN_CHANGE，而
 * config_pass_handler 靠它同步 cmdline 口令槽位。不清空后手动补一条，
 * 就会拿旧口令去登录。
 *
 * 主机名/端口/用户名三个框不能用这个默认动作 —— 前两个是 combobox，
 * 要的是 CBN_EDITCHANGE 且端口空串不清 Conf；所以它们各自传自己的
 * on_clear 回调进来。
 */
static void cn_passbox_default_clear(HWND edit, void *ctx)
{
    (void)ctx;
    SetWindowTextW(edit, L"");
    SendMessageW(GetParent(edit), WM_COMMAND,
                 MAKEWPARAM(GetDlgCtrlID(edit), EN_CHANGE), (LPARAM)edit);
}

/*
 * 通用：装清除按钮（可选眼睛）。
 *
 * icon_parent：图标挂靠的父窗口。纯 Edit 时就是文本控件本身；combobox
 *   时传 combo 顶层 —— 这样叉能贴到 combo 最右侧的箭头区。
 * text_edit：真正存文本的控件，EM_SETMARGINS 发给它让出右边距。
 *   纯 Edit 时与 icon_parent 相同；combobox 时是内部 Edit。
 *
 * 回调/上下文挂在 icon_parent 上（图标是它的子窗口，activate 时按 owner
 * 取回调）。同一父窗口反复 sync 只建一次图标，只更新回调和布局。
 */
void cn_clear_button_sync(HWND icon_parent, HWND text_edit, bool with_eye,
                          cn_clear_fn on_clear, cn_passbox_eye_fn eyetoggle,
                          void *ctx)
{
    HWND eye, clr;
    LONG_PTR style;

    if (!icon_parent || !IsWindow(icon_parent))
        return;
    if (!text_edit || !IsWindow(text_edit))
        text_edit = icon_parent;

    cn_icon_ensure_class();

    /* 记下文本控件，布局时才知道 EM_SETMARGINS 发给谁。 */
    SetPropW(icon_parent, CN_ICON_TEXTEDIT, (HANDLE)text_edit);

    /* 回调按父窗口分开挂；每次 sync 都刷新，切页重建后指向新控件。 */
    if (on_clear)
        SetPropW(icon_parent, CN_EDIT_ONCLEAR, (HANDLE)on_clear);
    if (eyetoggle)
        SetPropW(icon_parent, CN_EDIT_EYEFN, (HANDLE)eyetoggle);
    if (ctx)
        SetPropW(icon_parent, CN_EDIT_CTX, ctx);

    /*
     * 坑 1：系统 Edit / ComboBox 类不带 WS_CLIPCHILDREN，父窗口重绘会
     * 盖掉子窗口。补上，并用 SWP_FRAMECHANGED 让新样式立刻生效。
     */
    style = GetWindowLongPtrW(icon_parent, GWL_STYLE);
    if (!(style & WS_CLIPCHILDREN)) {
        SetWindowLongPtrW(icon_parent, GWL_STYLE, style | WS_CLIPCHILDREN);
        SetWindowPos(icon_parent, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    /* 叉：任何输入框都装，挂在 icon_parent 上。 */
    clr = (HWND)GetPropW(icon_parent, CN_PASSBOX_CLR);
    if (clr && !IsWindow(clr))
        clr = NULL;
    if (!clr) {
        clr = CreateWindowExW(0, CN_ICON_CLASS, L"", WS_CHILD | WS_VISIBLE,
                              0, 0, 10, 10, icon_parent, NULL,
                              GetModuleHandleW(NULL), NULL);
        if (clr) {
            SetPropW(clr, CN_ICON_KIND, (HANDLE)(INT_PTR)CN_KIND_CLEAR);
            SetPropW(clr, CN_ICON_OWNER, (HANDLE)icon_parent);
            SetPropW(icon_parent, CN_PASSBOX_CLR, (HANDLE)clr);
        }
    }

    /* 眼睛：只有密码框装，同样挂在 icon_parent 上。 */
    eye = (HWND)GetPropW(icon_parent, CN_PASSBOX_EYE);
    if (eye && !IsWindow(eye))
        eye = NULL;
    if (with_eye && !eye) {
        eye = CreateWindowExW(0, CN_ICON_CLASS, L"", WS_CHILD | WS_VISIBLE,
                              0, 0, 10, 10, icon_parent, NULL,
                              GetModuleHandleW(NULL), NULL);
        if (eye) {
            SetPropW(eye, CN_ICON_KIND, (HANDLE)(INT_PTR)CN_KIND_EYE);
            SetPropW(eye, CN_ICON_OWNER, (HANDLE)icon_parent);
            SetPropW(icon_parent, CN_PASSBOX_EYE, (HANDLE)eye);
        }
    }

    /* 属性标记：子类只装一次，sync 可能被反复调用。 */
    if (!GetPropW(icon_parent, CN_PASSBOX_SUBCLASS)) {
        if (SetWindowSubclass(icon_parent, cn_passbox_subproc,
                              CN_PASSBOX_SUB_ID, 0))
            SetPropW(icon_parent, CN_PASSBOX_SUBCLASS, (HANDLE)1);
    }

    cn_icon_layout(icon_parent);

    /*
     * 图标是新画的，两颗都要标记失效：
     *   - 眼睛：斜杠状态得按当前掩码态重算；
     *   - 叉：切页时面板在 WM_SETREDRAW=false 下销毁重建，恢复重绘后
     *     只有被 InvalidateRect 标记的子窗口才会重画。旧代码只 invalidate
     *     眼睛不管叉，切「会话→终端→会话」后叉就停在灰底没笔画的状态。
     */
    if (eye)
        InvalidateRect(eye, NULL, TRUE);
    if (clr)
        InvalidateRect(clr, NULL, TRUE);

    /*
     * cn: 关键——同步画一次，不等 WM_PAINT。
     * 切页重建时图标的 WM_PAINT 会被父窗口 redraw 状态吞掉，事后 invalidate
     * 又因 WS_CLIPCHILDREN 跳过子窗口区域，图标就停在灰底。这里用 GetDC
     * 立即画，彻底摆脱对 WM_PAINT 时机的依赖（画完仍 invalidate 一次，
     * 让系统有机会用 Paint 流程再画一遍，二者幂等）。
     */
    if (eye)
        cn_icon_sync_draw(eye);
    if (clr)
        cn_icon_sync_draw(clr);
}

void cn_passbox_icons_sync(HWND passbox,
                           cn_passbox_eye_fn eyetoggle, void *ctx)
{
    cn_clear_button_sync(passbox, passbox, true, cn_passbox_default_clear,
                         eyetoggle, ctx);
}

void cn_edit_clear_remove(HWND icon_parent)
{
    HWND eye, clr, textedit;

    if (!icon_parent || !IsWindow(icon_parent))
        return;

    eye = (HWND)GetPropW(icon_parent, CN_PASSBOX_EYE);
    clr = (HWND)GetPropW(icon_parent, CN_PASSBOX_CLR);
    /* cn: 装图标时记下的文本控件；移除后要把它的右边距还回去。 */
    textedit = (HWND)GetPropW(icon_parent, CN_ICON_TEXTEDIT);

    if (GetPropW(icon_parent, CN_PASSBOX_SUBCLASS)) {
        RemoveWindowSubclass(icon_parent, cn_passbox_subproc, CN_PASSBOX_SUB_ID);
        RemovePropW(icon_parent, CN_PASSBOX_SUBCLASS);
    }

    RemovePropW(icon_parent, CN_PASSBOX_EYE);
    RemovePropW(icon_parent, CN_PASSBOX_CLR);
    RemovePropW(icon_parent, CN_ICON_TEXTEDIT);
    RemovePropW(icon_parent, CN_EDIT_ONCLEAR);
    RemovePropW(icon_parent, CN_EDIT_EYEFN);
    RemovePropW(icon_parent, CN_EDIT_CTX);

    if (eye && IsWindow(eye))
        DestroyWindow(eye);
    if (clr && IsWindow(clr))
        DestroyWindow(clr);

    /*
     * cn: 恢复右边距为 0。串口模式下 host/port 框切换成「串口/波特率」
     * 后不需要清除按钮，图标拿掉，文字区也不该再留那截空白。
     */
    if (textedit && IsWindow(textedit))
        SendMessageW(textedit, EM_SETMARGINS, EC_RIGHTMARGIN,
                     (LPARAM)MAKELONG(0, 0));
}
