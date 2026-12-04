/*
 * cn-loading.c: 「正在连接」小转圈 + 结果勾/叉的公共模块实现。
 *
 * 从 sftpwin.c 抽出来的，行为与原版一致：
 *   - 18 逻辑像素的无边框 popup，贴在锚点旁；
 *   - SetTimer 33ms 推帧，8 段式灰度转圈；
 *   - 连完定格成绿勾 / 红叉；
 *   - 显隐由代码判断（owner 链是否前台），不靠 WS_EX_TOPMOST 硬顶。
 *
 * 只依赖 Win32 与 cn_dpi 折算，不碰 SftpWin，所以「文件传输」和「连接」
 * 两个入口都能直接复用。
 */

#include "putty.h"
#include <math.h>       /* sin/cos：8 段式转圈 */
#include "cn-loading.h"

/*
 * cn: DPI 折算。sftpwin.c 里也有一份，但那个是 static 的，模块化之后
 * 这里独立算一份，避免跨文件耦合。逻辑值与物理值的换算规则完全一致。
 */
static int cn_loading_dpi(int logical)
{
    static int cached_dpi = 0;

    if (!cached_dpi) {
        HDC dc = GetDC(NULL);
        int dpi = 96;

        if (dc) {
            int d = GetDeviceCaps(dc, LOGPIXELSX);
            ReleaseDC(NULL, dc);
            if (d > 0)
                dpi = d;
        }
        cached_dpi = dpi;
    }
    return MulDiv(logical, cached_dpi, 96);
}

/* 8 段式转圈：8 条径向短线，亮度沿圆周递减，frame 递增即旋转。 */
static void cn_loading_spinner_draw(HDC hdc, int frame, int cx, int cy, int r)
{
    for (int i = 0; i < 8; i++) {
        double ang = ((frame * 45 + i * 45) % 360) * 3.14159265358979 / 180.0;
        double ca = cos(ang), sa = sin(ang);
        int x1 = cx + (int)(ca * r * 0.45);
        int y1 = cy + (int)(sa * r * 0.45);
        int x2 = cx + (int)(ca * r);
        int y2 = cy + (int)(sa * r);
        /* 头部最亮（接近黑），尾部渐隐到浅灰。 */
        int v = 60 + i * 24;
        HPEN pen = CreatePen(PS_SOLID, cn_loading_dpi(2), RGB(v, v, v));
        HGDIOBJ old = SelectObject(hdc, pen);

        MoveToEx(hdc, x1, y1, NULL);
        LineTo(hdc, x2, y2);
        SelectObject(hdc, old);
        DeleteObject(pen);
    }
}

/* 画结果符号：done 状态下替代转圈，绿色勾或红色叉。 */
static void cn_loading_mark_draw(HDC hdc, const RECT *rc, int done)
{
    COLORREF c = (done == CN_LOADING_DONE_OK)
        ? RGB(16, 124, 16)      /* Windows 主题绿 */
        : RGB(196, 43, 28);     /* Windows 主题红 */
    HPEN pen = CreatePen(PS_SOLID, cn_loading_dpi(3), c);
    HGDIOBJ old = SelectObject(hdc, pen);
    int w = rc->right - rc->left, h = rc->bottom - rc->top;

    SetBkMode(hdc, TRANSPARENT);
    if (done == CN_LOADING_DONE_OK) {
        MoveToEx(hdc, rc->left + MulDiv(w, 22, 100),
                 rc->top + MulDiv(h, 55, 100), NULL);
        LineTo(hdc, rc->left + MulDiv(w, 42, 100),
               rc->top + MulDiv(h, 74, 100));
        LineTo(hdc, rc->left + MulDiv(w, 80, 100),
               rc->top + MulDiv(h, 28, 100));
    } else {
        MoveToEx(hdc, rc->left + MulDiv(w, 24, 100),
                 rc->top + MulDiv(h, 24, 100), NULL);
        LineTo(hdc, rc->left + MulDiv(w, 76, 100),
               rc->top + MulDiv(h, 76, 100));
        MoveToEx(hdc, rc->left + MulDiv(w, 76, 100),
                 rc->top + MulDiv(h, 24, 100), NULL);
        LineTo(hdc, rc->left + MulDiv(w, 24, 100),
               rc->top + MulDiv(h, 76, 100));
    }
    SelectObject(hdc, old);
    DeleteObject(pen);
}

/*
 * cn: owner 这条顶层窗口链现在是否占着前台。
 *
 * 用 GA_ROOTOWNER 把两侧都归到「根 owner」再比：这样子窗口弹出的下拉
 * 列表、owned 的对话框都算同一条链，不会因为临时弹出个 combo 列表就
 * 误判成「切走了」而闪一下。拿不到前台窗口时按「算在」处理。
 */
static bool cn_loading_owner_active(HWND owner)
{
    HWND fg = GetForegroundWindow();

    if (!fg)
        return true;
    return GetAncestor(fg, GA_ROOTOWNER) == GetAncestor(owner, GA_ROOTOWNER);
}

/*
 * cn: 按「owner 链是否前台」校正小转圈显隐。
 *
 * 这段是 2026-12-04 反复回归后定下的：WS_EX_TOPMOST 会跨程序残留，
 * 去掉又会被自家兄弟窗口盖住。所以显隐必须主动判断，不交给 z-order。
 * 显示期间再用 HWND_TOP 在本层拔尖（不带 TOPMOST 属性），压住同 owner
 * 的传输窗口/终端窗口，又不跨程序抢镜。
 */
static void cn_loading_update_visibility(CnLoading *ld)
{
    HWND hwnd = ld->spin;
    HWND owner;
    bool want = true;

    if (!hwnd || !IsWindow(hwnd))
        return;
    owner = GetWindow(hwnd, GW_OWNER);
    if (owner) {
        want = !IsIconic(owner) && IsWindowVisible(owner) &&
               cn_loading_owner_active(owner);
    }
    if (want != !!IsWindowVisible(hwnd)) {
        ShowWindow(hwnd, want ? SW_SHOWNOACTIVATE : SW_HIDE);
        if (want)
            UpdateWindow(hwnd);
    }
    if (!want)
        return;
    if (!GetWindow(hwnd, GW_HWNDPREV))
        return;
    SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static LRESULT CALLBACK cn_loading_proc(HWND hwnd, UINT msg,
                                        WPARAM wparam, LPARAM lparam)
{
    CnLoading *ld = (CnLoading *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
      case WM_TIMER:
        cn_loading_update_visibility(ld);
        if (!ld || !IsWindowVisible(hwnd))
            return 0;
        ld->frame++;
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;
      case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;

        GetClientRect(hwnd, &rc);
        if (ld && ld->done != CN_LOADING_DONE_NONE) {
            cn_loading_mark_draw(hdc, &rc, ld->done);
        } else {
            cn_loading_spinner_draw(hdc, ld ? ld->frame : 0,
                                    rc.right / 2, rc.bottom / 2,
                                    (rc.bottom < rc.right ? rc.bottom
                                                          : rc.right) / 2
                                    - cn_loading_dpi(1));
        }
        EndPaint(hwnd, &ps);
        return 0;
      }
      case WM_NCHITTEST:
        /* 不抢鼠标：下面的按钮/菜单照常响应点击。 */
        return HTTRANSPARENT;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void cn_loading_create_side(CnLoading *ld, HWND owner,
                            const RECT *anchor, HWND anchor_hwnd,
                            bool place_right)
{
    static const wchar_t spinclass[] = L"PuTTYSftpMenuSpin";
    HINSTANCE inst = GetModuleHandle(NULL);
    WNDCLASSW wc;
    RECT mr;
    int ssize, sx, sy;

    ld->spin = NULL;
    ld->frame = 0;
    ld->done = CN_LOADING_DONE_NONE;

    /* 锚点：给了矩形就用它，否则量窗口。 */
    if (anchor) {
        mr = *anchor;
    } else if (anchor_hwnd && IsWindow(anchor_hwnd)) {
        if (!GetWindowRect(anchor_hwnd, &mr))
            return;
    } else {
        return;                     /* 无锚点：不显示小转圈 */
    }
    if (owner && !IsWindow(owner))
        owner = NULL;

    ssize = cn_loading_dpi(18);
    /* 贴左：锚点左缘再往左让出 4px；贴右：锚点右缘再往右让出 3px。 */
    sx = place_right
        ? mr.right + cn_loading_dpi(3)
        : mr.left - ssize - cn_loading_dpi(4);
    sy = mr.top + ((mr.bottom - mr.top) - ssize) / 2;

    if (!GetClassInfoW(inst, spinclass, &wc)) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = cn_loading_proc;
        wc.hInstance = inst;
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = spinclass;
        RegisterClassW(&wc);
    }

    ld->spin = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        spinclass, NULL, WS_POPUP,
        sx, sy, ssize, ssize, owner, NULL, inst, NULL);
    if (!ld->spin)
        return;

    SetWindowLongPtrW(ld->spin, GWLP_USERDATA, (LONG_PTR)ld);
    SetTimer(ld->spin, 1, 33, NULL);
    /*
     * 首帧也走同一套判据。注意这里 ld->spin 已经赋值，所以
     * cn_loading_update_visibility 能正常读到；它有 !IsWindow 兜底。
     */
    cn_loading_update_visibility(ld);
    if (IsWindowVisible(ld->spin))
        UpdateWindow(ld->spin);
}

void cn_loading_create(CnLoading *ld, HWND owner,
                       const RECT *anchor, HWND anchor_hwnd)
{
    /* 默认贴左（配置框按钮场景）。 */
    cn_loading_create_side(ld, owner, anchor, anchor_hwnd, false);
}

void cn_loading_set_done(CnLoading *ld, bool ok)
{
    ld->done = ok ? CN_LOADING_DONE_OK : CN_LOADING_DONE_FAIL;
    if (ld->spin && IsWindow(ld->spin)) {
        KillTimer(ld->spin, 1);
        InvalidateRect(ld->spin, NULL, TRUE);
    }
}

void cn_loading_destroy(CnLoading *ld)
{
    if (ld->spin && IsWindow(ld->spin)) {
        KillTimer(ld->spin, 1);
        DestroyWindow(ld->spin);
    }
    ld->spin = NULL;
    ld->frame = 0;
    ld->done = CN_LOADING_DONE_NONE;
}

bool cn_loading_pump(CnLoading *ld, int msec)
{
    MSG msg;
    bool got = false;
    DWORD r;

    if (ld && ld->spin && IsWindow(ld->spin))
        cn_loading_update_visibility(ld);

    r = MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)msec, QS_ALLINPUT, 0);
    if (r == WAIT_OBJECT_0 || r == WAIT_TIMEOUT) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            got = true;
        }
    }
    return got;
}

void cn_loading_pump_ms(CnLoading *ld, int msec)
{
    DWORD start = GetTickCount();

    while (GetTickCount() - start < (DWORD)msec) {
        DWORD left = (DWORD)msec - (GetTickCount() - start);
        /*
         * 定格阶段 timer 已停，显隐得在这里手动校：用户这时候切去别的
         * 程序，勾/叉同样不许赖在最前面。
         */
        if (ld && ld->spin && IsWindow(ld->spin))
            cn_loading_update_visibility(ld);
        cn_loading_pump(ld, left > 30 ? 30 : (int)left);
    }
}
