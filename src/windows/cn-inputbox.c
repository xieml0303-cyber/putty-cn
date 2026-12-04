/*
 * cn-inputbox.c: 单行文字输入弹窗实现。
 *
 * 从 sftpwin.c 原样搬过来，行为不变。依赖 Windows 窗口 API 与
 * dup_mb_to_wc / sfree（putty.h）。
 */

#include <winsock2.h> /* 必须放在最前面 */

/*
 * 走 Unicode 窗口 API。工程全局没有定义 UNICODE，不在这里声明的话
 * CreateWindowW / GetWindowTextW 之类会按 ANSI 解析出别的名字。
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>

#include "putty.h"
#include "cn-inputbox.h"

typedef struct InputBox {
    HWND dlg, edit, ok, cancel;
    wchar_t *result;            /* 确定后指向编辑框内容副本 */
    int resultcap;
    bool accepted;
} InputBox;

static LRESULT CALLBACK cn_input_wndproc(HWND hwnd, UINT msg, WPARAM wparam,
                                         LPARAM lparam)
{
    InputBox *ib = (InputBox *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
      case WM_COMMAND:
        if (LOWORD(wparam) == IDOK && ib) {
            GetWindowTextW(ib->edit, ib->result, ib->resultcap);
            ib->accepted = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wparam) == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
      case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool cn_input_box(HWND parent, const char *title, const char *prompt,
                  wchar_t *buf, int cap)
{
    static const wchar_t classname[] = L"PuTTYSftpInputBox";
    HINSTANCE inst = GetModuleHandle(NULL);
    WNDCLASSW wc;
    InputBox ib;
    HWND hwnd;
    MSG msg;
    int x, y, w = 380, h = 170;
    RECT prc;

    memset(&ib, 0, sizeof(ib));
    ib.result = buf;
    ib.resultcap = cap;

    if (!GetClassInfoW(inst, classname, &wc)) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = cn_input_wndproc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = classname;
        RegisterClassW(&wc);
    }

    /* 居中到父窗口 */
    if (parent && GetWindowRect(parent, &prc)) {
        x = prc.left + (prc.right - prc.left - w) / 2;
        y = prc.top + (prc.bottom - prc.top - h) / 2;
    } else {
        x = y = CW_USEDEFAULT;
    }

    {
        wchar_t *wtitle = dup_mb_to_wc(CP_UTF8, title);
        hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, classname, wtitle,
                               WS_POPUP | WS_CAPTION | WS_SYSMENU,
                               x, y, w, h, parent, NULL, inst, NULL);
        sfree(wtitle);
    }
    if (!hwnd)
        return false;

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)&ib);
    ib.dlg = hwnd;

    {
        wchar_t *wprompt = dup_mb_to_wc(CP_UTF8, prompt);
        HWND label = CreateWindowExW(0, L"STATIC", wprompt,
                                      WS_CHILD | WS_VISIBLE,
                                      16, 16, w - 48, 20, hwnd, NULL,
                                      inst, NULL);
        SendMessageW(label, WM_SETFONT,
                     (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
        sfree(wprompt);
    }

    ib.edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", buf,
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                               ES_AUTOHSCROLL,
                               16, 44, w - 48, 24, hwnd, (HMENU)100,
                               inst, NULL);
    SendMessageW(ib.edit, WM_SETFONT,
                 (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    /* 全选，方便直接改名字 */
    SendMessageW(ib.edit, EM_SETSEL, 0, -1);

    ib.ok = CreateWindowW(L"BUTTON", L"确定",
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                           w - 190, 88, 80, 28, hwnd, (HMENU)IDOK, inst, NULL);
    ib.cancel = CreateWindowW(L"BUTTON", L"取消",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                               w - 100, 88, 80, 28, hwnd, (HMENU)IDCANCEL,
                               inst, NULL);
    SendMessageW(ib.ok, WM_SETFONT,
                 (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    SendMessageW(ib.cancel, WM_SETFONT,
                 (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);

    if (parent)
        EnableWindow(parent, FALSE);

    ShowWindow(hwnd, SW_SHOW);
    SetFocus(ib.edit);

    /*
     * 本地模态循环。
     *
     * ⚠️ 别用 IsDialogMessageW：本窗是自绘 WS_POPUP，没有对话框模板，
     * 它会把消息按「父窗是对话框」去解释，实测会把文件传输主窗最小化
     * （历史遗留：早先「确认覆盖」弹窗也踩过同一个坑）。
     *
     * 这里只需要 Esc 取消、Enter 确认两条，其余（Tab 在输入框与按钮间
     * 切换）交给默认过程 —— 系统对 WS_TABSTOP 子控件本来就有基本支持。
     */
    while (IsWindow(hwnd) && GetMessageW(&msg, NULL, 0, 0)) {
        bool mine = (msg.hwnd == hwnd || IsChild(hwnd, msg.hwnd));

        if (mine && msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_ESCAPE) {
                DestroyWindow(hwnd);
                break;
            }
            if (msg.wParam == VK_RETURN) {
                SendMessageW(hwnd, WM_COMMAND,
                             MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)ib.ok);
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (parent) {
        EnableWindow(parent, TRUE);
        /*
         * 模态弹窗关闭后把焦点还给父窗：不这么做的话，Windows 只把
         * Z 序往后挪一格（不置底、不最小化），全屏窗口一盖上去，
         * 看起来就像传输窗口「收进任务栏」了（主人 2026-11-26 实测）。
         */
        SetForegroundWindow(parent);
    }

    return ib.accepted;
}
