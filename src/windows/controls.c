/*
 * controls.c: routines to self-manage the controls in a dialog
 * box.
 */

/*
 * Possible TODO in new cross-platform config box stuff:
 *
 *  - When lining up two controls alongside each other, I wonder if
 *    we could conveniently arrange to centre them vertically?
 *    Particularly ugly in the current setup is the `Add new
 *    forwarded port:' static next to the rather taller `Remove'
 *    button.
 */

#include <assert.h>
#include <ctype.h>
#include <wctype.h>

#include "putty.h"
#include "misc.h"
#include "dialog.h"

#include <commctrl.h>

#include "cn-folder-icon.h"

#define GAPBETWEEN 3
#define GAPWITHIN 1
#define GAPXBOX 7
/*
 * cn: 组框上下留白 4→3 DU（2026-12-07）。配置框模板高度固定，中文
 * 页面内容普遍比英文高；「窗口/外观」「窗口/高亮」两页的底部控件
 * 会压到全局按钮行上。每个组框各收 3 DU（顶部 1、底部 2），这两页
 * 的四个/两个组框分别省 12/6 DU，其余页面只是略微收紧，不影响观感。
 */
#define GAPYBOX 3
#define DLGWIDTH 168
#define STATICHEIGHT 8
#define TITLEHEIGHT 12
#define CHECKBOXHEIGHT 8
#define RADIOHEIGHT 8
#define EDITHEIGHT 12
#define LISTHEIGHT 11
#define LISTINCREMENT 8
#define COMBOHEIGHT 12
#define PUSHBTNHEIGHT 14
#define PROGBARHEIGHT 14

/*
 * Colour used for radio-button labels that are not the current
 * choice: a mid grey, dark enough to stay readable on the dialog
 * background but clearly lighter than normal text.
 */
#define DIMMED_TEXT_COLOUR RGB(128, 128, 128)

/*
 * A dimmed drop-down list is painted from a picture of itself, which
 * has to be thrown away whenever the text it shows changes.
 */
static void combo_dim_invalidate(HWND combo);

DECL_WINDOWS_FUNCTION(static, void, InitCommonControls, (void));
DECL_WINDOWS_FUNCTION(static, BOOL, MakeDragList, (HWND));
DECL_WINDOWS_FUNCTION(static, int, LBItemFromPt, (HWND, POINT, BOOL));
DECL_WINDOWS_FUNCTION(static, void, DrawInsert, (HWND, HWND, int));

void init_common_controls(void)
{
    HMODULE comctl32_module = load_system32_dll("comctl32.dll");
    GET_WINDOWS_FUNCTION(comctl32_module, InitCommonControls);
    GET_WINDOWS_FUNCTION(comctl32_module, MakeDragList);
    GET_WINDOWS_FUNCTION(comctl32_module, LBItemFromPt);
    GET_WINDOWS_FUNCTION(comctl32_module, DrawInsert);
    p_InitCommonControls();
}

void ctlposinit(struct ctlpos *cp, HWND hwnd,
                int leftborder, int rightborder, int topborder)
{
    RECT r, r2;
    cp->hwnd = hwnd;
    cp->font = SendMessage(hwnd, WM_GETFONT, 0, 0);
    cp->ypos = topborder;
    GetClientRect(hwnd, &r);
    r2.left = r2.top = 0;
    r2.right = 4;
    r2.bottom = 8;
    MapDialogRect(hwnd, &r2);
    cp->dlu4inpix = r2.right;
    cp->width = (r.right * 4) / (r2.right) - 2 * GAPBETWEEN;
    cp->xoff = leftborder;
    cp->width -= leftborder + rightborder;
}

/* cn: 只收 ASCII 的编辑框子类，定义在后文，控件创建处先引用到。 */
static LRESULT CALLBACK ascii_edit_subclass(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclass_id, DWORD_PTR ref_data);

/*
 * Subclass for a radio button. The control keeps its ordinary
 * BS_AUTORADIOBUTTON behaviour, so the dialog manager still handles
 * the click and the mutual exclusion, but its appearance is painted
 * here instead of by the theme engine: the selected option is drawn
 * in the normal text colour and the rest are dimmed, which a themed
 * button gives no way to do.
 */
static LRESULT CALLBACK radio_button_subclass(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclass_id, DWORD_PTR ref_data)
{
    switch (msg) {
      case WM_ERASEBKGND:
        /*
         * The whole client area is repainted in WM_PAINT, so there
         * is no point letting the default handler flicker the
         * background in first.
         */
        return TRUE;

      case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r, rr, tr;
        wchar_t text[128];
        bool selected = SendMessage(hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED;
        bool disabled = !IsWindowEnabled(hwnd);
        COLORREF textcol = disabled ? GetSysColor(COLOR_GRAYTEXT) :
            selected ? GetSysColor(COLOR_WINDOWTEXT) : DIMMED_TEXT_COLOUR;
        int d = 11;                    /* indicator diameter, pixels */
        HGDIOBJ oldpen, oldbrush, oldfont;
        HPEN pen;
        TEXTMETRIC tm;
        int texty;

        GetClientRect(hwnd, &r);
        GetWindowTextW(hwnd, text, lenof(text));

        SetBkMode(hdc, TRANSPARENT);
        FillRect(hdc, &r, GetSysColorBrush(COLOR_BTNFACE));

        /*
         * cn: 先把文字量出来，再决定圆圈画在哪。
         *
         * 置了 ref_data 的组（会话页「连接类型」）要把「圆圈 + 间距 +
         * 文字」当作一个整体在列内居中：三列中心正好落在 1/6、1/2、
         * 5/6，整行铺开。默认组仍然左对齐，跟原来的版式一致。
         */
        oldfont = SelectObject(hdc, (HGDIOBJ)(ULONG_PTR)
                               SendMessage(hwnd, WM_GETFONT, 0, 0));
        GetTextMetrics(hdc, &tm);
        texty = r.top + (r.bottom - r.top - tm.tmHeight) / 2;
        tr = r;
        tr.top = texty;
        tr.bottom = texty + tm.tmHeight;

        /*
         * The indicator, at the left edge and vertically centred in
         * the control (or centred along with the label, see above).
         */
        rr.left = r.left + 1;
        if (ref_data) {
            RECT calc = tr;
            int textw, unitw, startx;

            calc.right = 10000;
            DrawTextW(hdc, text, -1, &calc, DT_CALCRECT | DT_SINGLELINE);
            textw = calc.right - calc.left;
            unitw = d + 4 + textw;
            startx = r.left + (r.right - r.left - unitw) / 2;
            if (startx < r.left + 1)
                startx = r.left + 1;
            rr.left = startx;
        }
        rr.top = r.top + (r.bottom - r.top - d) / 2;
        rr.right = rr.left + d;
        rr.bottom = rr.top + d;

        pen = CreatePen(PS_SOLID, 1, textcol);
        oldpen = SelectObject(hdc, pen);
        oldbrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Ellipse(hdc, rr.left, rr.top, rr.right, rr.bottom);
        if (selected) {
            /*
             * A smaller filled ellipse inside the ring is what a
             * classic selected radio button looks like.
             */
            HBRUSH dot = CreateSolidBrush(textcol);
            SelectObject(hdc, dot);
            Ellipse(hdc, rr.left + 3, rr.top + 3,
                    rr.right - 2, rr.bottom - 2);
            SelectObject(hdc, oldbrush);
            DeleteObject(dot);
        } else {
            SelectObject(hdc, oldbrush);
        }
        SelectObject(hdc, oldpen);
        DeleteObject(pen);

        /*
         * The label starts just right of the indicator. The control is
         * only a few pixels taller than the font's line height, so
         * DT_VCENTER would push the text off the bottom; it is centred
         * on the glyph box instead (measured above).
         * DrawText is used so the '&' shortcut marker is handled.
         */
        tr.left = rr.right + 4;
        SetTextColor(hdc, textcol);
        DrawTextW(hdc, text, -1, &tr, DT_LEFT | DT_SINGLELINE);
        SelectObject(hdc, oldfont);

        EndPaint(hwnd, &ps);
        return 0;
      }
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}


/*
 * cn: 本仓库内部字符串统一是 UTF-8，而 Windows 控件的 ANSI 入口按
 * 进程代码页（GetACP）解码 —— 简体中文系统上是 936，UTF-8 字节会被
 * 当成 GBK 解码，界面整片乱码。
 *
 * 早先靠 manifest 里的 <activeCodePage>UTF-8</activeCodePage> 把进程
 * 代码页抬到 65001 绕开这件事，但那条声明只在 Windows 10 1903 及以上
 * 生效，老系统直接忽略，装上去照样乱码。所以现在声明已经删掉，凡是要
 * 把 char * 交给控件的场合一律显式转宽字符走 W 接口，彻底不依赖进程
 * 代码页。调用方负责 sfree 返回值。
 */
static wchar_t *cn_w(const char *s)
{
    return dup_mb_to_wc(CP_UTF8, s ? s : "");
}

HWND doctl(struct ctlpos *cp, RECT r, const char *wclass, int wstyle,
           int exstyle, const char *wtext, int wid)
{
    HWND ctl;
    /*
     * Note nonstandard use of RECT. This is deliberate: by
     * transforming the width and height directly we arrange to
     * have all supposedly same-sized controls really same-sized.
     */

    r.left += cp->xoff;
    MapDialogRect(cp->hwnd, &r);

    /*
     * We can pass in cp->hwnd == NULL, to indicate a dry run
     * without creating any actual controls.
     */
    if (cp->hwnd) {
        wchar_t *wclassw = cn_w(wclass);
        wchar_t *wtextw = cn_w(wtext);
        ctl = CreateWindowExW(exstyle, wclassw, wtextw, wstyle,
                              r.left, r.top, r.right, r.bottom,
                              cp->hwnd, (HMENU)(ULONG_PTR)wid, hinst, NULL);
        sfree(wclassw);
        sfree(wtextw);
        SendMessageW(ctl, WM_SETFONT, (WPARAM)cp->font, MAKELPARAM(true, 0));

        if (!strcmp(wclass, "LISTBOX")) {
            /*
             * Bizarre Windows bug: the list box calculates its
             * number of lines based on the font it has at creation
             * time, but sending it WM_SETFONT doesn't cause it to
             * recalculate. So now, _after_ we've sent it
             * WM_SETFONT, we explicitly resize it (to the same
             * size it was already!) to force it to reconsider.
             */
            SetWindowPos(ctl, NULL, 0, 0, r.right, r.bottom,
                         SWP_NOACTIVATE | SWP_NOCOPYBITS |
                         SWP_NOMOVE | SWP_NOZORDER);
        }
    } else
        ctl = NULL;
    return ctl;
}

/*
 * A title bar across the top of a sub-dialog.
 */
void bartitle(struct ctlpos *cp, const char *name, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.right = cp->width;
    r.top = cp->ypos;
    r.bottom = STATICHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, name, id);
}

/*
 * Begin a grouping box, with or without a group title.
 */
void beginbox(struct ctlpos *cp, const char *name, int idbox)
{
    cp->boxystart = cp->ypos;
    if (!name)
        cp->boxystart -= STATICHEIGHT / 2;
    if (name)
        cp->ypos += STATICHEIGHT;
    cp->ypos += GAPYBOX;
    cp->width -= 2 * GAPXBOX;
    cp->xoff += GAPXBOX;
    cp->boxid = idbox;
    cp->boxtext = name;
}

/*
 * End a grouping box.
 */
void endbox(struct ctlpos *cp)
{
    RECT r;
    cp->xoff -= GAPXBOX;
    cp->width += 2 * GAPXBOX;
    cp->ypos += GAPYBOX - GAPBETWEEN;
    r.left = GAPBETWEEN;
    r.right = cp->width;
    r.top = cp->boxystart;
    r.bottom = cp->ypos - cp->boxystart;
    doctl(cp, r, "BUTTON", BS_GROUPBOX | WS_CHILD | WS_VISIBLE, 0,
          cp->boxtext ? cp->boxtext : "", cp->boxid);
    cp->ypos += GAPYBOX;
}

/*
 * A static line, followed by a full-width edit box.
 */
void editboxfw(struct ctlpos *cp, bool password, bool readonly,
               const char *text, int staticid, int editid)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.right = cp->width;

    if (text) {
        r.top = cp->ypos;
        r.bottom = STATICHEIGHT;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, text, staticid);
        cp->ypos += STATICHEIGHT + GAPWITHIN;
    }
    r.top = cp->ypos;
    r.bottom = EDITHEIGHT;
    doctl(cp, r, "EDIT",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
          (password ? ES_PASSWORD : 0) |
          (readonly ? ES_READONLY : 0),
          WS_EX_CLIENTEDGE, "", editid);
    cp->ypos += EDITHEIGHT + GAPBETWEEN;
}

/*
 * A static line, followed by a full-width combo box.
 */
void combobox(struct ctlpos *cp, const char *text, int staticid, int listid)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.right = cp->width;

    if (text) {
        r.top = cp->ypos;
        r.bottom = STATICHEIGHT;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, text, staticid);
        cp->ypos += STATICHEIGHT + GAPWITHIN;
    }
    r.top = cp->ypos;
    r.bottom = COMBOHEIGHT * 10;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          CBS_DROPDOWN | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", listid);
    cp->ypos += COMBOHEIGHT + GAPBETWEEN;
}

struct radio { const char *text; int id; };

static void radioline_common(struct ctlpos *cp, const char *text, int id,
                             int nacross, struct radio *buttons, int nbuttons,
                             bool cn_center)
{
    RECT r;
    int group;
    int i;
    int j;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    if (text) {
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, text, id);
    } else {
        r.right = r.bottom = 0;
    }

    group = WS_GROUP;
    i = 0;
    for (j = 0; j < nbuttons; j++) {
        const char *btext = buttons[j].text;
        int bid = buttons[j].id;

        if (i == nacross) {
            cp->ypos += r.bottom + (nacross > 1 ? GAPBETWEEN : GAPWITHIN);
            i = 0;
        }
        r.left = GAPBETWEEN + i * (cp->width + GAPBETWEEN) / nacross;
        if (j < nbuttons-1)
            r.right =
                (i + 1) * (cp->width + GAPBETWEEN) / nacross - r.left;
        else
            r.right = cp->width - r.left;
        r.top = cp->ypos;
        r.bottom = RADIOHEIGHT;
        /*
         * The button keeps its ordinary BS_AUTORADIOBUTTON type so
         * that the dialog manager still maintains the mutual
         * exclusion and check state; the drawing is taken over by a
         * subclass instead, because a themed radio button ignores
         * WM_CTLCOLORBTN's text colour and there is no other way to
         * show the unselected options dimmed.
         */
        {
            HWND btn = doctl(cp, r, "BUTTON",
                             BS_NOTIFY | BS_AUTORADIOBUTTON | WS_CHILD |
                             WS_VISIBLE | WS_TABSTOP | group, 0, btext, bid);
            /*
             * ref_data 只传「是否居中」，绘制端据此决定圆圈与文字的
             * 起始位置；其余行为一律不变。
             */
            SetWindowSubclass(btn, radio_button_subclass, 1,
                              cn_center ? 1 : 0);
        }
        group = 0;
        i++;
    }
    cp->ypos += r.bottom + GAPBETWEEN;
}

/*
 * A set of radio buttons on the same line, with a static above
 * them. `nacross' dictates how many parts the line is divided into
 * (you might want this not to equal the number of buttons if you
 * needed to line up some 2s and some 3s to look good in the same
 * panel).
 *
 * There's a bit of a hack in here to ensure that if nacross
 * exceeds the actual number of buttons, the rightmost button
 * really does get all the space right to the edge of the line, so
 * you can do things like
 *
 * (*) Button1  (*) Button2  (*) ButtonWithReallyLongTitle
 */
void radioline(struct ctlpos *cp, const char *text, int id, int nacross, ...)
{
    va_list ap;
    struct radio *buttons;
    int i, nbuttons;

    va_start(ap, nacross);
    nbuttons = 0;
    while (1) {
        const char *btext = va_arg(ap, const char *);
        if (!btext)
            break;
        (void) va_arg(ap, int); /* id */
        nbuttons++;
    }
    va_end(ap);
    buttons = snewn(nbuttons, struct radio);
    va_start(ap, nacross);
    for (i = 0; i < nbuttons; i++) {
        buttons[i].text = va_arg(ap, const char *);
        buttons[i].id = va_arg(ap, int);
    }
    va_end(ap);
    radioline_common(cp, text, id, nacross, buttons, nbuttons, false);
    sfree(buttons);
}

/*
 * A set of radio buttons on the same line, without a static above
 * them. Otherwise just like radioline.
 */
void bareradioline(struct ctlpos *cp, int nacross, ...)
{
    va_list ap;
    struct radio *buttons;
    int i, nbuttons;

    va_start(ap, nacross);
    nbuttons = 0;
    while (1) {
        const char *btext = va_arg(ap, const char *);
        if (!btext)
            break;
        (void) va_arg(ap, int); /* id */
        nbuttons++;
    }
    va_end(ap);
    buttons = snewn(nbuttons, struct radio);
    va_start(ap, nacross);
    for (i = 0; i < nbuttons; i++) {
        buttons[i].text = va_arg(ap, const char *);
        buttons[i].id = va_arg(ap, int);
    }
    va_end(ap);
    radioline_common(cp, NULL, 0, nacross, buttons, nbuttons, false);
    sfree(buttons);
}

/*
 * A set of radio buttons on multiple lines, with a static above
 * them.
 */
void radiobig(struct ctlpos *cp, const char *text, int id, ...)
{
    va_list ap;
    struct radio *buttons;
    int i, nbuttons;

    va_start(ap, id);
    nbuttons = 0;
    while (1) {
        const char *btext = va_arg(ap, const char *);
        if (!btext)
            break;
        (void) va_arg(ap, int); /* id */
        nbuttons++;
    }
    va_end(ap);
    buttons = snewn(nbuttons, struct radio);
    va_start(ap, id);
    for (i = 0; i < nbuttons; i++) {
        buttons[i].text = va_arg(ap, const char *);
        buttons[i].id = va_arg(ap, int);
    }
    va_end(ap);
    radioline_common(cp, text, id, 1, buttons, nbuttons, false);
    sfree(buttons);
}

/*
 * A single standalone checkbox.
 */
void checkbox(struct ctlpos *cp, const char *text, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = CHECKBOXHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | BS_AUTOCHECKBOX | WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0,
          text, id);
}

/*
 * cn: 判断一个宽字符是不是「拉丁单词内」的字符。折行时只有断在
 * 这种字符中间才算错（会把 word 劈成两半）；中文汉字之间随处可断，
 * 不受此限。
 */
static bool wrap_is_latin_word_char(WCHAR c)
{
    return (c >= L'0' && c <= L'9') ||
           (c >= L'a' && c <= L'z') ||
           (c >= L'A' && c <= L'Z') ||
           c == L'_';
}

/*
 * Wrap a piece of text for a static text control. Returns the
 * wrapped text (a malloc'ed string containing \ns), and also
 * returns the number of lines required.
 *
 * The text passed in is always UTF-8, but the static control that
 * displays it is an ANSI control: the -W/-A character-set mismatch
 * is resolved one level up, when the string is handed to
 * SetDlgItemText/create. Measurement has to happen in the same
 * character space as that final conversion, so this function
 * converts to wide characters first and measures with the wide-entry
 * GDI calls. Measuring the raw UTF-8 bytes through the ANSI entry
 * points makes GDI decode UTF-8 as the active code page, so a
 * three-byte CJK sequence is billed as three glyphs instead of one;
 * the computed break point then lands far short of the real control
 * width and lines wrap early. Deciding break points on a wide string
 * makes the break offsets exact, since one wide character is one
 * `\n`-free unit no matter what the code page is.
 */
char *staticwrap(struct ctlpos *cp, HWND hwnd, const char *text, int *lines)
{
    HDC hdc = GetDC(hwnd);
    int width, nlines, j, nwchars;
    WCHAR *wtext, *wp;
    INT *pwidths, nfit;
    SIZE size;
    RECT r;
    HFONT oldfont, newfont;
    strbuf *sb;

    /* Count wide characters (excluding the terminating NUL). */
    nwchars = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (nwchars <= 0) {
        /*
         * Nothing measurable (empty string, or the conversion failed).
         * Hand the text through unchanged as a single line.
         */
        if (lines) *lines = 1;
        return dupstr(text);
    }
    nwchars--;                         /* drop the NUL */

    wtext = snewn(nwchars + 1, WCHAR);
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wtext, nwchars + 1);

    sb = strbuf_new();
    wp = wtext;
    pwidths = snewn(nwchars + 1, INT);

    /*
     * Work out the width the text will need to fit in, by doing
     * the same adjustment that the `statictext' function itself
     * will perform.
     */
    SetMapMode(hdc, MM_TEXT);          /* ensure logical units == pixels */
    r.left = r.top = r.bottom = 0;
    r.right = cp->width;
    MapDialogRect(hwnd, &r);
    width = r.right;

    nlines = 1;

    /*
     * We must select the correct font into the HDC before calling
     * GetTextExtent*, or silly things will happen.
     */
    newfont = (HFONT)SendMessage(hwnd, WM_GETFONT, 0, 0);
    oldfont = SelectObject(hdc, newfont);

    while (*wp) {
        int remaining = nwchars - (int)(wp - wtext);
        int take;

        if (!GetTextExtentExPointW(hdc, wp, remaining, width,
                                   &nfit, pwidths, &size) ||
            nfit >= remaining) {
            /*
             * Either GetTextExtentExPointW returned failure, or the
             * whole of the rest of the text fits on this line.
             * Either way, we stop wrapping, copy the remainder of
             * the input string unchanged to the output, and leave.
             */
            int nbytes = WideCharToMultiByte(CP_UTF8, 0, wp, -1,
                                             NULL, 0, NULL, NULL);
            if (nbytes > 0) {
                char *tail = snewn(nbytes, char);
                WideCharToMultiByte(CP_UTF8, 0, wp, -1, tail, nbytes,
                                    NULL, NULL);
                put_datapl(sb, ptrlen_from_asciz(tail));
                sfree(tail);
            }
            break;
        }

        /*
         * Pick where to break this line.
         *
         * Chinese has no spaces between words, so a break between two
         * CJK characters is perfectly normal. A break is only wrong
         * when it lands in the middle of a Latin word: there we back
         * up to the preceding space so the word stays in one piece.
         * The earlier code backed up to a space unconditionally, which
         * on mostly-Chinese text found the one or two spaces in the
         * line and broke there, leaving a short first line and a
         * nearly empty second one.
         */
        take = nfit;
        if (nfit > 0 && nfit < remaining &&
            wrap_is_latin_word_char(wp[nfit-1]) &&
            wrap_is_latin_word_char(wp[nfit])) {
            for (j = nfit; j > 0; j--) {
                if (iswspace(wp[j])) {
                    take = j;
                    break;
                }
            }
        }

        /* Emit the first `take` wide characters, back in UTF-8. */
        {
            int nbytes = WideCharToMultiByte(CP_UTF8, 0, wp, take,
                                             NULL, 0, NULL, NULL);
            if (nbytes > 0) {
                char *chunk = snewn(nbytes + 1, char);
                WideCharToMultiByte(CP_UTF8, 0, wp, take, chunk, nbytes,
                                    NULL, NULL);
                put_data(sb, chunk, nbytes);
                sfree(chunk);
            }
        }
        put_byte(sb, '\n');

        wp += take;
        while (*wp && iswspace(*wp))
            wp++;

        nlines++;
    }

    SelectObject(hdc, oldfont);
    ReleaseDC(cp->hwnd, hdc);

    if (lines) *lines = nlines;

    sfree(pwidths);
    sfree(wtext);

    return strbuf_to_str(sb);
}

/*
 * A single standalone static text control.
 */
void statictext(struct ctlpos *cp, const char *text, int lines, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = STATICHEIGHT * lines;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "STATIC",
          WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
          0, text, id);
}

/*
 * An owner-drawn static text control for a panel title.
 */
void paneltitle(struct ctlpos *cp, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = TITLEHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
          0, NULL, id);
}

/*
 * A button on the right hand side, with a static to its left.
 */
void staticbtn(struct ctlpos *cp, const char *stext, int sid,
               const char *btext, int bid)
{
    const int height = (PUSHBTNHEIGHT > STATICHEIGHT ?
                        PUSHBTNHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    rpos = GAPBETWEEN + 3 * (cp->width + GAPBETWEEN) / 4;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext, bid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * A simple push button.
 */
void button(struct ctlpos *cp, const char *btext, int bid, bool defbtn,
            int height)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = height;

    /* Q67655: the _dialog box_ must know which button is default
     * as well as the button itself knowing */
    if (defbtn && cp->hwnd)
        SendMessage(cp->hwnd, DM_SETDEFID, bid, 0);

    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP |
          (defbtn ? BS_DEFPUSHBUTTON : 0) | BS_PUSHBUTTON,
          0, btext, bid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * Like staticbtn, but two buttons.
 */
void static2btn(struct ctlpos *cp, const char *stext, int sid,
                const char *btext1, int bid1, const char *btext2, int bid2)
{
    const int height = (PUSHBTNHEIGHT > STATICHEIGHT ?
                        PUSHBTNHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid1, rwid2, rpos1, rpos2;

    rpos1 = GAPBETWEEN + (cp->width + GAPBETWEEN) / 2;
    rpos2 = GAPBETWEEN + 3 * (cp->width + GAPBETWEEN) / 4;
    lwid = rpos1 - 2 * GAPBETWEEN;
    rwid1 = rpos2 - rpos1 - GAPBETWEEN;
    rwid2 = cp->width + GAPBETWEEN - rpos2;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos1;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid1;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext1, bid1);

    r.left = rpos2;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid2;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext2, bid2);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * An edit control on the right hand side, with a static to its left.
 */
static void staticedit_internal(struct ctlpos *cp, const char *stext,
                                int sid, int eid, int percentedit,
                                int style)
{
    const int height = (EDITHEIGHT > STATICHEIGHT ?
                        EDITHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    rpos =
        GAPBETWEEN + (100 - percentedit) * (cp->width + GAPBETWEEN) / 100;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - EDITHEIGHT) / 2;
    r.right = rwid;
    r.bottom = EDITHEIGHT;
    doctl(cp, r, "EDIT",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | style,
          WS_EX_CLIENTEDGE, "", eid);

    cp->ypos += height + GAPBETWEEN;
}

void staticedit(struct ctlpos *cp, const char *stext,
                int sid, int eid, int percentedit)
{
    staticedit_internal(cp, stext, sid, eid, percentedit, 0);
}

void staticpassedit(struct ctlpos *cp, const char *stext,
                    int sid, int eid, int percentedit)
{
    staticedit_internal(cp, stext, sid, eid, percentedit, ES_PASSWORD);
}

/*
 * A drop-down list box on the right hand side, with a static to
 * its left.
 */
void staticddl(struct ctlpos *cp, const char *stext,
               int sid, int lid, int percentlist)
{
    const int height = (COMBOHEIGHT > STATICHEIGHT ?
                        COMBOHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    rpos =
        GAPBETWEEN + (100 - percentlist) * (cp->width + GAPBETWEEN) / 100;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - EDITHEIGHT) / 2;
    r.right = rwid;
    r.bottom = COMBOHEIGHT*4;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          CBS_DROPDOWNLIST | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", lid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * A combo box on the right hand side, with a static to its left.
 */
void staticcombo(struct ctlpos *cp, const char *stext,
                 int sid, int lid, int percentlist)
{
    const int height = (COMBOHEIGHT > STATICHEIGHT ?
                        COMBOHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    rpos =
        GAPBETWEEN + (100 - percentlist) * (cp->width + GAPBETWEEN) / 100;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - EDITHEIGHT) / 2;
    r.right = rwid;
    r.bottom = COMBOHEIGHT*10;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          CBS_DROPDOWN | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", lid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * A static, with a full-width drop-down list box below it.
 */
void staticddlbig(struct ctlpos *cp, const char *stext,
                  int sid, int lid)
{
    RECT r;

    if (stext) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
        cp->ypos += STATICHEIGHT;
    }

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = COMBOHEIGHT*4;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          CBS_DROPDOWNLIST | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", lid);
    cp->ypos += COMBOHEIGHT + GAPBETWEEN;
}

/*
 * A big multiline edit control with a static labelling it.
 */
void bigeditctrl(struct ctlpos *cp, const char *stext,
                 int sid, int eid, int lines)
{
    RECT r;

    if (stext) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
    }

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = EDITHEIGHT + (lines - 1) * STATICHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "EDIT",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE,
          WS_EX_CLIENTEDGE, "", eid);
}

/*
 * A list box with a static labelling it.
 */
/*
 * Font used by a ruled list box. It is derived from the dialog font at
 * a larger size, so the history list is easier to read than the rest
 * of the panel. Cached across dialogs: the source font handle is
 * remembered so the derived font is rebuilt if it ever changes.
 */
#define RULEDLIST_FONT_PERCENT 130

static HFONT ruledlist_font = NULL;
static HFONT ruledlist_font_src = NULL;

static HFONT ruledlist_getfont(HFONT src)
{
    LOGFONT lf;

    if (!src || !GetObject(src, sizeof(lf), &lf))
        return NULL;
    if (ruledlist_font && ruledlist_font_src == src)
        return ruledlist_font;

    lf.lfHeight = MulDiv(lf.lfHeight, RULEDLIST_FONT_PERCENT, 100);
    if (lf.lfHeight == 0)
        lf.lfHeight = -12;

    if (ruledlist_font)
        DeleteObject(ruledlist_font);
    ruledlist_font = CreateFontIndirect(&lf);
    ruledlist_font_src = src;
    return ruledlist_font;
}

/*
 * cn: 会话历史列表的两列表格布局。
 *
 * 左列主机名、右列端口号，中间一条竖线。端口列宽度固定为「五位数字
 * 加左右各一份内边距」，数字在列内水平居中，这样端口既不会随着自身
 * 位数变化，也不会随着主机名长短左右漂移，并且两侧留白对称。
 *
 * 调用者须已把列表字体选进 hdc，否则量到的是别的字号。
 */
#define HOSTPORT_GAP 6          /* 文字与竖线、与边框之间的距离 */
#define HOSTPORT_DIGITS 5

/*
 * 端口列的宽度：恰好容得下最宽的五个数字，再加左右各一份边距。
 *
 * 这里必须左右各留一份：早先只给右侧留，列的可用宽度正好等于文字
 * 宽度，DT_CENTER 之后文字紧贴竖线，看着根本不居中。
 */
static int hostport_colwidth(HDC hdc)
{
    int widest = 0;
    int i;

    /*
     * 取「十个阿拉伯数字里最宽的那一个」乘以五，而不是量一串
     * "00000"：数字若不等宽，只量 0 会让 8 之类的宽数字略微挤出
     * 格子。这样得到的宽度恰好容得下任意五位数，又不留多余空白。
     */
    for (i = 0; i < 10; i++) {
        char d = (char)('0' + i);
        SIZE sz;

        if (GetTextExtentPoint32(hdc, &d, 1, &sz) && sz.cx > widest)
            widest = sz.cx;
    }
    if (widest <= 0)
        widest = 12;

    return widest * HOSTPORT_DIGITS + 2 * HOSTPORT_GAP;
}

/*
 * 左列文字区的左边界（listbox 客户坐标）。
 *
 * 与 cn_listbox_text_right 配对：行内改名编辑框要跟列表自绘的文字落在
 * 同一条竖线上，靠的就是这个缩进。算法留在本文件，dialog.c 不要另抄
 * 一份 HOSTPORT_GAP。
 *
 * 取不到就返回 -1。
 */
int cn_listbox_text_left(HWND listbox)
{
    RECT cr;

    if (!listbox || !GetClientRect(listbox, &cr))
        return -1;

    return cr.left + HOSTPORT_GAP;
}

/*
 * 左列文字区的右边界（listbox 客户坐标）。
 *
 * 会话页的行内改名编辑框要浮在这一行上，右边界必须停在端口列的分割线
 * 之前：再往右就压住端口号那一列了，看着像要把端口一起改掉。这里把
 * 「分割线在哪」的算法收在一处，免得 dialog.c 自己另抄一份，日后改
 * 端口列宽度两边不同步。
 *
 * 取不到就返回 -1，调用者自行回退到整行宽度。
 */
int cn_listbox_text_right(HWND listbox)
{
    RECT cr;
    HDC hdc;
    HFONT font, oldfont = NULL;
    int x;

    if (!listbox || !GetClientRect(listbox, &cr))
        return -1;

    hdc = GetDC(listbox);
    if (!hdc)
        return -1;

    font = (HFONT)SendMessage(listbox, WM_GETFONT, 0, 0);
    if (font)
        oldfont = SelectObject(hdc, font);

    x = cr.right - hostport_colwidth(hdc) - HOSTPORT_GAP;

    if (oldfont)
        SelectObject(hdc, oldfont);
    ReleaseDC(listbox, hdc);

    return x;
}

/*
 * 竖线由每行自己在 WM_DRAWITEM 里画自己那一段。
 *
 * 早先的写法是在 WM_PAINT 里补画一条贯穿客户区全高的竖线，有两个
 * 毛病：选中项变化时列表只重绘那一行，补画的整条线被排在局部重绘
 * 之外，线会闪没；而且它按客户区全高画，越过了最后一条记录，空行
 * 里也留着尾巴。改成逐行绘制后，局部重绘自动带上本行的线，线的
 * 长度也天然等于有记录的行数。
 */
static void hostport_rule(HDC hdc, RECT r, int x)
{
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(208, 208, 208));

    if (!pen)
        return;

    HPEN oldpen = SelectObject(hdc, pen);
    MoveToEx(hdc, x, r.top, NULL);
    LineTo(hdc, x, r.bottom);
    SelectObject(hdc, oldpen);
    DeleteObject(pen);
}

/*
 * 整个列表重绘时（换页、滚动、窗口尺寸变化）逐行补线。
 *
 * WM_DRAWITEM 只管有记录的行，所以这里也只补有记录的行：用
 * LB_GETITEMRECT 问出每个条目自己的矩形，绝不按客户区全高去画。
 */
static LRESULT CALLBACK hostport_rule_subclass(HWND hwnd, UINT msg,
                                               WPARAM wParam, LPARAM lParam,
                                               UINT_PTR id, DWORD_PTR ref)
{
    LRESULT ret = DefSubclassProc(hwnd, msg, wParam, lParam);

    if (msg == WM_PAINT) {
        int count = (int)SendMessage(hwnd, LB_GETCOUNT, 0, 0);
        HDC hdc = count > 0 ? GetDC(hwnd) : NULL;

        if (hdc) {
            HFONT font = (HFONT)SendMessage(hwnd, WM_GETFONT, 0, 0);
            HFONT oldfont = font ? SelectObject(hdc, font) : NULL;
            int x = 0;
            RECT cr;
            int i;

            if (GetClientRect(hwnd, &cr))
                x = cr.right - hostport_colwidth(hdc);

            /*
             * 只为真正存在的条目画线。LB_GETITEMRECT 对超出可见区
             * 的条目也会给出坐标，裁剪由剪辑区负责，不会画到框外。
             */
            for (i = 0; i < count; i++) {
                RECT ir;
                if (SendMessage(hwnd, LB_GETITEMRECT, i,
                                (LPARAM)&ir))
                    hostport_rule(hdc, ir, x);
            }

            if (oldfont)
                SelectObject(hdc, oldfont);
            ReleaseDC(hwnd, hdc);
        }
    }

    return ret;
}

void listbox(struct ctlpos *cp, const char *stext,
             int sid, int lid, int lines, bool multi, bool ruledlines,
             bool hostportcols)
{
    RECT r;

    if (stext != NULL) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
    }

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = LISTHEIGHT + (lines - 1) * LISTINCREMENT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "LISTBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          LBS_NOTIFY | LBS_HASSTRINGS | LBS_USETABSTOPS |
          (ruledlines ? LBS_OWNERDRAWFIXED : 0) |
          (multi ? LBS_MULTIPLESEL : 0),
          WS_EX_CLIENTEDGE, "", lid);

    if (ruledlines && cp->hwnd) {
        /*
         * A ruled list uses a larger font than the rest of the panel,
         * so its rows are taller too. Set both explicitly: the row
         * height must be measured from the font actually in use, or
         * the text gets clipped.
         */
        HFONT bigfont = ruledlist_getfont((HFONT)cp->font);
        HDC hdc;
        HFONT oldfont;
        TEXTMETRIC tm;
        int rowheight;

        if (bigfont)
            SendDlgItemMessage(cp->hwnd, lid, WM_SETFONT,
                               (WPARAM)bigfont, MAKELPARAM(true, 0));

        hdc = GetDC(cp->hwnd);
        oldfont = SelectObject(hdc, bigfont ? bigfont
                                  : (HFONT)cp->font);
        GetTextMetrics(hdc, &tm);
        SelectObject(hdc, oldfont);
        ReleaseDC(cp->hwnd, hdc);

        /*
         * Keep the row tight: the box height comes from the dialog
         * layout and cannot grow, so any padding here costs a whole
         * extra row at the bottom. The text is centred in the row by
         * DrawText, so no padding is needed for it to look right.
         */
        rowheight = tm.tmHeight + tm.tmExternalLeading;
        if (rowheight < 1)
            rowheight = 1;
        SendDlgItemMessage(cp->hwnd, lid, LB_SETITEMHEIGHT, 0,
                           (LPARAM)rowheight);

        /* cn: 两列表格需要一条贯穿整列高度的竖线。 */
        if (hostportcols) {
            HWND lbhwnd = GetDlgItem(cp->hwnd, lid);
            if (lbhwnd)
                SetWindowSubclass(lbhwnd, hostport_rule_subclass, 1, 0);
        }
    }
}

/*
 * A tab-control substitute when a real tab control is unavailable.
 */
void ersatztab(struct ctlpos *cp, const char *stext, int sid, int lid,
               int s2id)
{
    const int height = (COMBOHEIGHT > STATICHEIGHT ?
                        COMBOHEIGHT : STATICHEIGHT);
    RECT r;
    int bigwid, lwid, rwid, rpos;
    static const int BIGGAP = 15;
    static const int MEDGAP = 3;

    bigwid = cp->width + 2 * GAPBETWEEN - 2 * BIGGAP;
    cp->ypos += MEDGAP;
    rpos = BIGGAP + (bigwid + BIGGAP) / 2;
    lwid = rpos - 2 * BIGGAP;
    rwid = bigwid + BIGGAP - rpos;

    r.left = BIGGAP;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - COMBOHEIGHT) / 2;
    r.right = rwid;
    r.bottom = COMBOHEIGHT * 10;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP |
          CBS_DROPDOWNLIST | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", lid);

    cp->ypos += height + MEDGAP + GAPBETWEEN;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = 2;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE | SS_ETCHEDHORZ,
          0, "", s2id);
}

/*
 * A static line, followed by an edit control on the left hand side
 * and a button on the right.
 */
void editbutton(struct ctlpos *cp, const char *stext, int sid,
                int eid, const char *btext, int bid)
{
    const int height = (EDITHEIGHT > PUSHBTNHEIGHT ?
                        EDITHEIGHT : PUSHBTNHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = STATICHEIGHT;
    cp->ypos += r.bottom + GAPWITHIN;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    rpos = GAPBETWEEN + 3 * (cp->width + GAPBETWEEN) / 4;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - EDITHEIGHT) / 2;
    r.right = lwid;
    r.bottom = EDITHEIGHT;
    doctl(cp, r, "EDIT",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
          WS_EX_CLIENTEDGE, "", eid);

    r.left = rpos;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext, bid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * A special control for manipulating an ordered preference list
 * (eg. for cipher selection).
 * XXX: this is a rough hack and could be improved.
 */
void prefslist(struct prefslist *hdl, struct ctlpos *cp, int lines,
               const char *stext, int sid, int listid, int upbid, int dnbid)
{
    const static int percents[] = { 5, 75, 20 };
    RECT r;
    int xpos, percent = 0, i;
    int listheight = LISTHEIGHT + (lines - 1) * LISTINCREMENT;
    const int BTNSHEIGHT = 2*PUSHBTNHEIGHT + GAPBETWEEN;
    int totalheight, buttonpos;

    /* Squirrel away IDs. */
    hdl->listid = listid;
    hdl->upbid  = upbid;
    hdl->dnbid  = dnbid;

    /* The static label. */
    if (stext != NULL) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
    }

    if (listheight > BTNSHEIGHT) {
        totalheight = listheight;
        buttonpos = (listheight - BTNSHEIGHT) / 2;
    } else {
        totalheight = BTNSHEIGHT;
        buttonpos = 0;
    }

    for (i=0; i<3; i++) {
        int left, wid;
        xpos = (cp->width + GAPBETWEEN) * percent / 100;
        left = xpos + GAPBETWEEN;
        percent += percents[i];
        xpos = (cp->width + GAPBETWEEN) * percent / 100;
        wid = xpos - left;

        switch (i) {
          case 1: {
            /* The drag list box. */
            r.left = left; r.right = wid;
            r.top = cp->ypos; r.bottom = listheight;
            HWND ctl = doctl(cp, r, "LISTBOX",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                             WS_VSCROLL | LBS_HASSTRINGS | LBS_USETABSTOPS,
                             WS_EX_CLIENTEDGE,
                             "", listid);
            p_MakeDragList(ctl);
            break;
          }

          case 2:
            /* The "Up" and "Down" buttons. */
            /* XXX worry about accelerators if we have more than one
             * prefslist on a panel */
            r.left = left; r.right = wid;
            r.top = cp->ypos + buttonpos; r.bottom = PUSHBTNHEIGHT;
            doctl(cp, r, "BUTTON",
                  BS_NOTIFY | WS_CHILD | WS_VISIBLE |
                  WS_TABSTOP | BS_PUSHBUTTON,
                  0, "上移(&U)", upbid);

            r.left = left; r.right = wid;
            r.top = cp->ypos + buttonpos + PUSHBTNHEIGHT + GAPBETWEEN;
            r.bottom = PUSHBTNHEIGHT;
            doctl(cp, r, "BUTTON",
                  BS_NOTIFY | WS_CHILD | WS_VISIBLE |
                  WS_TABSTOP | BS_PUSHBUTTON,
                  0, "下移(&D)", dnbid);

            break;

        }
    }

    cp->ypos += totalheight + GAPBETWEEN;

}

/*
 * Helper function for prefslist: move item in list box.
 */
static void pl_moveitem(HWND hwnd, int listid, int src, int dst)
{
    int tlen, val;
    wchar_t *txt;
    /* Get the item's data. */
    tlen = SendDlgItemMessageW (hwnd, listid, LB_GETTEXTLEN, src, 0);
    txt = snewn(tlen+1, wchar_t);
    SendDlgItemMessageW (hwnd, listid, LB_GETTEXT, src, (LPARAM) txt);
    val = SendDlgItemMessageW (hwnd, listid, LB_GETITEMDATA, src, 0);
    /* Deselect old location. */
    SendDlgItemMessageW (hwnd, listid, LB_SETSEL, false, src);
    /* Delete it at the old location. */
    SendDlgItemMessageW (hwnd, listid, LB_DELETESTRING, src, 0);
    /* Insert it at new location. */
    SendDlgItemMessageW (hwnd, listid, LB_INSERTSTRING, dst,
                         (LPARAM) txt);
    SendDlgItemMessage (hwnd, listid, LB_SETITEMDATA, dst,
                        (LPARAM) val);
    /* Set selection. */
    SendDlgItemMessage (hwnd, listid, LB_SETCURSEL, dst, 0);
    sfree (txt);
}

int pl_itemfrompt(HWND hwnd, POINT cursor, bool scroll)
{
    int ret;
    POINT uppoint, downpoint;
    int updist, downdist, upitem, downitem, i;

    /*
     * Ghastly hackery to try to figure out not which
     * _item_, but which _gap between items_, the user
     * is pointing at. We do this by first working out
     * which list item is under the cursor, and then
     * working out how far the cursor would have to
     * move up or down before the answer was different.
     * Then we put the insertion point _above_ the
     * current item if the upper edge is closer than
     * the lower edge, or _below_ it if vice versa.
     */
    ret = p_LBItemFromPt(hwnd, cursor, scroll);
    if (ret == -1)
        return ret;
    ret = p_LBItemFromPt(hwnd, cursor, false);
    updist = downdist = 0;
    for (i = 1; i < 4096 && (!updist || !downdist); i++) {
        uppoint = downpoint = cursor;
        uppoint.y -= i;
        downpoint.y += i;
        upitem = p_LBItemFromPt(hwnd, uppoint, false);
        downitem = p_LBItemFromPt(hwnd, downpoint, false);
        if (!updist && upitem != ret)
            updist = i;
        if (!downdist && downitem != ret)
            downdist = i;
    }
    if (downdist < updist)
        ret++;
    return ret;
}

/*
 * Handler for prefslist above.
 *
 * Return value has bit 0 set if the dialog box procedure needs to
 * return true from handling this message; it has bit 1 set if a
 * change may have been made in the contents of the list.
 */
int handle_prefslist(struct prefslist *hdl,
                     int *array, int maxmemb,
                     bool is_dlmsg, HWND hwnd,
                     WPARAM wParam, LPARAM lParam)
{
    int i;
    int ret = 0;

    if (is_dlmsg) {

        if ((int)wParam == hdl->listid) {
            DRAGLISTINFO *dlm = (DRAGLISTINFO *)lParam;
            int dest = 0;              /* initialise to placate gcc */
            switch (dlm->uNotification) {
              case DL_BEGINDRAG:
                /* Add a dummy item to make pl_itemfrompt() work
                 * better.
                 * FIXME: this causes scrollbar glitches if the count of
                 *        listbox contains >= its height. */
                hdl->dummyitem =
                    SendDlgItemMessageW(hwnd, hdl->listid,
                                        LB_ADDSTRING, 0, (LPARAM) L"");

                hdl->srcitem = p_LBItemFromPt(dlm->hWnd, dlm->ptCursor, true);
                hdl->dragging = false;
                /* XXX hack Q183115 */
                SetWindowLongPtr(hwnd, DWLP_MSGRESULT, true);
                ret |= 1; break;
              case DL_CANCELDRAG:
                p_DrawInsert(hwnd, dlm->hWnd, -1);     /* Clear arrow */
                SendDlgItemMessage(hwnd, hdl->listid,
                                   LB_DELETESTRING, hdl->dummyitem, 0);
                hdl->dragging = false;
                ret |= 1; break;
              case DL_DRAGGING:
                hdl->dragging = true;
                dest = pl_itemfrompt(dlm->hWnd, dlm->ptCursor, true);
                if (dest > hdl->dummyitem) dest = hdl->dummyitem;
                p_DrawInsert (hwnd, dlm->hWnd, dest);
                if (dest >= 0)
                    SetWindowLongPtr(hwnd, DWLP_MSGRESULT, DL_MOVECURSOR);
                else
                    SetWindowLongPtr(hwnd, DWLP_MSGRESULT, DL_STOPCURSOR);
                ret |= 1; break;
              case DL_DROPPED:
                if (hdl->dragging) {
                    dest = pl_itemfrompt(dlm->hWnd, dlm->ptCursor, true);
                    if (dest > hdl->dummyitem) dest = hdl->dummyitem;
                    p_DrawInsert (hwnd, dlm->hWnd, -1);
                }
                SendDlgItemMessage(hwnd, hdl->listid,
                                   LB_DELETESTRING, hdl->dummyitem, 0);
                if (hdl->dragging) {
                    hdl->dragging = false;
                    if (dest >= 0) {
                        /* Correct for "missing" item. */
                        if (dest > hdl->srcitem) dest--;
                        pl_moveitem(hwnd, hdl->listid, hdl->srcitem, dest);
                    }
                    ret |= 2;
                }
                ret |= 1; break;
            }
        }

    } else {

        if (((LOWORD(wParam) == hdl->upbid) ||
             (LOWORD(wParam) == hdl->dnbid)) &&
            ((HIWORD(wParam) == BN_CLICKED) ||
             (HIWORD(wParam) == BN_DOUBLECLICKED))) {
            /* Move an item up or down the list. */
            /* Get the current selection, if any. */
            int selection = SendDlgItemMessage (hwnd, hdl->listid, LB_GETCURSEL, 0, 0);
            if (selection == LB_ERR) {
                MessageBeep(0);
            } else {
                int nitems;
                /* Get the total number of items. */
                nitems = SendDlgItemMessage (hwnd, hdl->listid, LB_GETCOUNT, 0, 0);
                /* Should we do anything? */
                if (LOWORD(wParam) == hdl->upbid && (selection > 0))
                    pl_moveitem(hwnd, hdl->listid, selection, selection - 1);
                else if (LOWORD(wParam) == hdl->dnbid && (selection < nitems - 1))
                    pl_moveitem(hwnd, hdl->listid, selection, selection + 1);
                ret |= 2;
            }

        }

    }

    if (array) {
        /* Update array to match the list box. */
        for (i=0; i < maxmemb; i++)
            array[i] = SendDlgItemMessage (hwnd, hdl->listid, LB_GETITEMDATA,
                                           i, 0);
    }

    return ret;
}

/*
 * A progress bar (from Common Controls). We like our progress bars
 * to be smooth and unbroken, without those ugly divisions; some
 * older compilers may not support that, but that's life.
 */
void progressbar(struct ctlpos *cp, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = PROGBARHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;

    doctl(cp, r, PROGRESS_CLASS, WS_CHILD | WS_VISIBLE
#ifdef PBS_SMOOTH
          | PBS_SMOOTH
#endif
          , WS_EX_CLIENTEDGE, "", id);
}

/* ----------------------------------------------------------------------
 * Platform-specific side of portable dialog-box mechanism.
 */

/*
 * This function takes a string, escapes all the ampersands, and
 * places a single (unescaped) ampersand in front of the first
 * occurrence of the given shortcut character (which may be
 * NO_SHORTCUT).
 *
 * Return value is a malloc'ed copy of the processed version of the
 * string.
 */
static char *shortcut_escape(const char *text, char shortcut)
{
    if (!text)
        return NULL;                   /* sfree won't choke on this */

    strbuf *sb = strbuf_new();
    shortcut = tolower((unsigned char)shortcut);

    const char *p = text;
    while (*p) {
        if (shortcut != NO_SHORTCUT &&
            tolower((unsigned char)*p) == shortcut) {
            put_byte(sb, '&');
            shortcut = NO_SHORTCUT;    /* stop it happening twice */
        } else if (*p == '&') {
            put_byte(sb, '&');
        }
        put_byte(sb, *p++);
    }
    return strbuf_to_str(sb);
}

void winctrl_add_shortcuts(struct dlgparam *dp, struct winctrl *c)
{
    int i;
    for (i = 0; i < lenof(c->shortcuts); i++)
        if (c->shortcuts[i] != NO_SHORTCUT) {
            unsigned char s = tolower((unsigned char)c->shortcuts[i]);
            /*
             * The dialog holds the controls of every panel at once,
             * even though only one panel is visible, and the Chinese
             * labels reuse letters across panels. Count the claims
             * instead of requiring uniqueness, so a duplicate is
             * harmless and removing one panel's control does not
             * clear the letter for another panel's.
             */
            if (dp->shortcuts[s] < 255)
                dp->shortcuts[s]++;
        }
}

void winctrl_rem_shortcuts(struct dlgparam *dp, struct winctrl *c)
{
    int i;
    for (i = 0; i < lenof(c->shortcuts); i++)
        if (c->shortcuts[i] != NO_SHORTCUT) {
            unsigned char s = tolower((unsigned char)c->shortcuts[i]);
            if (dp->shortcuts[s])
                dp->shortcuts[s]--;
        }
}

static int winctrl_cmp_byctrl(void *av, void *bv)
{
    struct winctrl *a = (struct winctrl *)av;
    struct winctrl *b = (struct winctrl *)bv;
    if (a->ctrl < b->ctrl)
        return -1;
    else if (a->ctrl > b->ctrl)
        return +1;
    else
        return 0;
}
static int winctrl_cmp_byid(void *av, void *bv)
{
    struct winctrl *a = (struct winctrl *)av;
    struct winctrl *b = (struct winctrl *)bv;
    if (a->base_id < b->base_id)
        return -1;
    else if (a->base_id > b->base_id)
        return +1;
    else
        return 0;
}
static int winctrl_cmp_byctrl_find(void *av, void *bv)
{
    dlgcontrol *a = (dlgcontrol *)av;
    struct winctrl *b = (struct winctrl *)bv;
    if (a < b->ctrl)
        return -1;
    else if (a > b->ctrl)
        return +1;
    else
        return 0;
}
static int winctrl_cmp_byid_find(void *av, void *bv)
{
    int *a = (int *)av;
    struct winctrl *b = (struct winctrl *)bv;
    if (*a < b->base_id)
        return -1;
    else if (*a >= b->base_id + b->num_ids)
        return +1;
    else
        return 0;
}

void winctrl_init(struct winctrls *wc)
{
    wc->byctrl = newtree234(winctrl_cmp_byctrl);
    wc->byid = newtree234(winctrl_cmp_byid);
}
void winctrl_cleanup(struct winctrls *wc)
{
    struct winctrl *c;

    while ((c = index234(wc->byid, 0)) != NULL) {
        winctrl_remove(wc, c);
        sfree(c->data);
        sfree(c);
    }

    freetree234(wc->byctrl);
    freetree234(wc->byid);
    wc->byctrl = wc->byid = NULL;
}

void winctrl_add(struct winctrls *wc, struct winctrl *c)
{
    struct winctrl *ret;
    if (c->ctrl) {
        ret = add234(wc->byctrl, c);
        assert(ret == c);
    }
    ret = add234(wc->byid, c);
    assert(ret == c);
}

void winctrl_remove(struct winctrls *wc, struct winctrl *c)
{
    struct winctrl *ret;
    ret = del234(wc->byctrl, c);
    ret = del234(wc->byid, c);
    assert(ret == c);
}

struct winctrl *winctrl_findbyctrl(struct winctrls *wc, dlgcontrol *ctrl)
{
    return find234(wc->byctrl, ctrl, winctrl_cmp_byctrl_find);
}

struct winctrl *winctrl_findbyid(struct winctrls *wc, int id)
{
    return find234(wc->byid, &id, winctrl_cmp_byid_find);
}

struct winctrl *winctrl_findbyindex(struct winctrls *wc, int index)
{
    return index234(wc->byid, index);
}

static void move_windows(HWND hwnd, int base_id, int num_ids, LONG dy)
{
    if (!dy)
        return;
    for (int i = 0; i < num_ids; i++) {
        HWND win = GetDlgItem(hwnd, base_id + i);

        RECT rect;
        if (!GetWindowRect(win, &rect))
            continue;

        POINT p;
        p.x = rect.left;
        p.y = rect.top + dy;
        if (!ScreenToClient(hwnd, &p))
            continue;

        SetWindowPos(win, NULL, p.x, p.y, 0, 0,
                     SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
    }
}

void winctrl_layout(struct dlgparam *dp, struct winctrls *wc,
                    struct ctlpos *cp, struct controlset *s, int *id)
{
    struct ctlpos columns[16];
    int ncols, colstart, colspan;

    struct ctlpos tabdelays[16];
    dlgcontrol *tabdelayed[16];
    int ntabdelays;

    struct ctlpos pos;

    char shortcuts[MAX_SHORTCUTS_PER_CTRL];
    int nshortcuts;
    char *escaped;
    int i, actual_base_id, base_id, num_ids, align_id_relative;
    void *data;

    base_id = *id;

    ctrlset_normalise_aligns(s);

    /* Start a containing box, if we have a boxname. */
    if (s->boxname && *s->boxname) {
        struct winctrl *c = snew(struct winctrl);
        c->ctrl = NULL;
        c->base_id = c->align_id = base_id;
        c->num_ids = 1;
        c->data = NULL;
        memset(c->shortcuts, NO_SHORTCUT, lenof(c->shortcuts));
        winctrl_add(wc, c);
        beginbox(cp, s->boxtitle, base_id);
        base_id++;
    }

    /* Draw a title, if we have one. */
    if (!s->boxname && s->boxtitle) {
        struct winctrl *c = snew(struct winctrl);
        c->ctrl = NULL;
        c->base_id = c->align_id = base_id;
        c->num_ids = 1;
        c->data = dupstr(s->boxtitle);
        memset(c->shortcuts, NO_SHORTCUT, lenof(c->shortcuts));
        winctrl_add(wc, c);
        paneltitle(cp, base_id);
        base_id++;
    }

    /* Initially we have just one column. */
    ncols = 1;
    columns[0] = *cp;                  /* structure copy */

    /* And initially, there are no pending tab-delayed controls. */
    ntabdelays = 0;

    /* Loop over each control in the controlset. */
    for (i = 0; i < s->ncontrols; i++) {
        dlgcontrol *ctrl = s->ctrls[i];

        /*
         * Generic processing that pertains to all control types.
         * At the end of this if statement, we'll have produced
         * `ctrl' (a pointer to the control we have to create, or
         * think about creating, in this iteration of the loop),
         * `pos' (a suitable ctlpos with which to position it), and
         * `c' (a winctrl structure to receive details of the
         * dialog IDs). Or we'll have done a `continue', if it was
         * CTRL_COLUMNS and doesn't require any control creation at
         * all.
         */
        if (ctrl->type == CTRL_COLUMNS) {
            assert((ctrl->columns.ncols == 1) ^ (ncols == 1));

            if (ncols == 1) {
                /*
                 * We're splitting into multiple columns.
                 */
                int lpercent, rpercent, lx, rx, i;

                ncols = ctrl->columns.ncols;
                assert(ncols <= lenof(columns));
                for (i = 1; i < ncols; i++)
                    columns[i] = columns[0];   /* structure copy */

                lpercent = 0;
                for (i = 0; i < ncols; i++) {
                    rpercent = lpercent + ctrl->columns.percentages[i];
                    lx = columns[i].xoff + lpercent *
                        (columns[i].width + GAPBETWEEN) / 100;
                    rx = columns[i].xoff + rpercent *
                        (columns[i].width + GAPBETWEEN) / 100;
                    columns[i].xoff = lx;
                    columns[i].width = rx - lx - GAPBETWEEN;
                    lpercent = rpercent;
                }
            } else {
                /*
                 * We're recombining the various columns into one.
                 */
                int maxy = columns[0].ypos;
                int i;
                for (i = 1; i < ncols; i++)
                    if (maxy < columns[i].ypos)
                        maxy = columns[i].ypos;
                ncols = 1;
                columns[0] = *cp;      /* structure copy */
                columns[0].ypos = maxy;
            }

            continue;
        } else if (ctrl->type == CTRL_TABDELAY) {
            int i;

            assert(!ctrl->delay_taborder);
            ctrl = ctrl->tabdelay.ctrl;

            for (i = 0; i < ntabdelays; i++)
                if (tabdelayed[i] == ctrl)
                    break;
            assert(i < ntabdelays);    /* we have to have found it */

            pos = tabdelays[i];        /* structure copy */

            colstart = colspan = -1;   /* indicate this was tab-delayed */

        } else {
            /*
             * If it wasn't one of those, it's a genuine control;
             * so we'll have to compute a position for it now, by
             * checking its column span.
             */
            int col;

            colstart = COLUMN_START(ctrl->column);
            colspan = COLUMN_SPAN(ctrl->column);

            pos = columns[colstart];   /* structure copy */
            pos.width = columns[colstart+colspan-1].width +
                (columns[colstart+colspan-1].xoff - columns[colstart].xoff);

            for (col = colstart; col < colstart+colspan; col++)
                if (pos.ypos < columns[col].ypos)
                    pos.ypos = columns[col].ypos;

            /*
             * If this control is to be tabdelayed, add it to the
             * tabdelay list, and unset pos.hwnd to inhibit actual
             * control creation.
             */
            if (ctrl->delay_taborder) {
                assert(ntabdelays < lenof(tabdelays));
                tabdelays[ntabdelays] = pos;   /* structure copy */
                tabdelayed[ntabdelays] = ctrl;
                ntabdelays++;
                pos.hwnd = NULL;
            }
        }

        /* Most controls don't need anything in c->data. */
        data = NULL;

        /* And they all start off with no shortcuts registered. */
        memset(shortcuts, NO_SHORTCUT, lenof(shortcuts));
        nshortcuts = 0;

        /* Almost all controls start at base_id. */
        actual_base_id = base_id;

        /* For vertical alignment purposes, the most relevant control
         * in a group is usually the last one. But that can be
         * overridden occasionally. */
        align_id_relative = -1;

        /*
         * Now we're ready to actually create the control, by
         * switching on its type.
         */
        switch (ctrl->type) {
          case CTRL_TEXT:
            if (ctrl->text.wrap) {
                char *wrapped, *escaped;
                int lines;
                num_ids = 1;
                wrapped = staticwrap(&pos, cp->hwnd,
                                     ctrl->label, &lines);
                escaped = shortcut_escape(wrapped, NO_SHORTCUT);
                statictext(&pos, escaped, lines, base_id);
                sfree(escaped);
                sfree(wrapped);
            } else {
                num_ids = 1;
                editboxfw(&pos, false, true, NULL, 0, base_id);
                {
                    wchar_t *wlabel = cn_w(ctrl->label);
                    SetDlgItemTextW(pos.hwnd, base_id, wlabel);
                    sfree(wlabel);
                }
                MakeDlgItemBorderless(pos.hwnd, base_id);
            }
            break;
          case CTRL_EDITBOX:
            num_ids = 2;               /* static, edit */
            escaped = shortcut_escape(ctrl->label,
                                      ctrl->editbox.shortcut);
            shortcuts[nshortcuts++] = ctrl->editbox.shortcut;
            if (ctrl->editbox.percentwidth == 100) {
                if (ctrl->editbox.has_list)
                    combobox(&pos, escaped,
                             base_id, base_id+1);
                else
                    editboxfw(&pos, ctrl->editbox.password, false, escaped,
                              base_id, base_id+1);
            } else {
                if (ctrl->editbox.has_list) {
                    staticcombo(&pos, escaped, base_id, base_id+1,
                                ctrl->editbox.percentwidth);
                } else {
                    (ctrl->editbox.password ? staticpassedit : staticedit)
                        (&pos, escaped, base_id, base_id+1,
                         ctrl->editbox.percentwidth);
                }
            }
            if (ctrl->editbox.cn_cue) {
                /* cn: greyed placeholder for the edit control */
                HWND cn_edit = GetDlgItem(pos.hwnd, base_id + 1);
                if (cn_edit) {
                    wchar_t cn_wbuf[128];
                    int cn_n = MultiByteToWideChar(
                        CP_UTF8, 0, ctrl->editbox.cn_cue, -1,
                        cn_wbuf, (int)lenof(cn_wbuf));
                    if (cn_n > 0)
                        SendMessageW(cn_edit, EM_SETCUEBANNER, TRUE,
                                     (LPARAM)cn_wbuf);
                }
            }
            /*
             * cn: 只收 ASCII 的输入框（主机名 / 用户名）。
             *
             * 在控件建好后挂过滤子类；combobox 的编辑区是内部 EDIT，
             * 要把子类挂到它身上才有用。
             */
            if (ctrl->editbox.cn_ascii_only) {
                HWND cn_target = GetDlgItem(pos.hwnd, base_id + 1);
                if (ctrl->editbox.has_list && cn_target)
                    cn_target = FindWindowEx(cn_target, NULL, "EDIT", NULL);
                if (cn_target)
                    SetWindowSubclass(cn_target, ascii_edit_subclass, 3, 0);
            }
            sfree(escaped);
            break;
          case CTRL_RADIO: {
            num_ids = ctrl->radio.nbuttons + 1;   /* label as well */
            struct radio *buttons;
            int i;

            escaped = shortcut_escape(ctrl->label,
                                      ctrl->radio.shortcut);
            shortcuts[nshortcuts++] = ctrl->radio.shortcut;

            buttons = snewn(ctrl->radio.nbuttons, struct radio);

            for (i = 0; i < ctrl->radio.nbuttons; i++) {
                buttons[i].text =
                    shortcut_escape(ctrl->radio.buttons[i],
                                    (char)(ctrl->radio.shortcuts ?
                                           ctrl->radio.shortcuts[i] :
                                           NO_SHORTCUT));
                buttons[i].id = base_id + 1 + i;
                if (ctrl->radio.shortcuts) {
                    assert(nshortcuts < MAX_SHORTCUTS_PER_CTRL);
                    shortcuts[nshortcuts++] = ctrl->radio.shortcuts[i];
                }
            }

            radioline_common(&pos, escaped, base_id,
                             ctrl->radio.ncolumns,
                             buttons, ctrl->radio.nbuttons,
                             ctrl->radio.cn_center);

            for (i = 0; i < ctrl->radio.nbuttons; i++) {
                sfree((char *)buttons[i].text);
            }
            sfree(buttons);
            sfree(escaped);
            break;
          }
          case CTRL_CHECKBOX:
            num_ids = 1;
            escaped = shortcut_escape(ctrl->label,
                                      ctrl->checkbox.shortcut);
            shortcuts[nshortcuts++] = ctrl->checkbox.shortcut;
            checkbox(&pos, escaped, base_id);
            sfree(escaped);
            break;
          case CTRL_BUTTON:
            escaped = shortcut_escape(ctrl->label,
                                      ctrl->button.shortcut);
            shortcuts[nshortcuts++] = ctrl->button.shortcut;
            if (ctrl->button.iscancel)
                actual_base_id = IDCANCEL;
            num_ids = 1;
            button(&pos, escaped, actual_base_id, ctrl->button.isdefault,
                   ctrl->button.cn_editheight ? EDITHEIGHT : PUSHBTNHEIGHT);
            if (ctrl->button.cn_smallfont && pos.hwnd) {
                /* cn: one pixel smaller so the label fits unclipped */
                HWND cn_btn = GetDlgItem(pos.hwnd, actual_base_id);
                if (cn_btn) {
                    HFONT cn_font = (HFONT)SendMessage(cn_btn, WM_GETFONT,
                                                       0, 0);
                    LOGFONT cn_lf;
                    static HFONT cn_small = NULL;
                    if (cn_font &&
                        GetObject(cn_font, sizeof(cn_lf), &cn_lf)) {
                        if (cn_lf.lfHeight < 0)
                            cn_lf.lfHeight += 1;   /* slightly smaller */
                        else if (cn_lf.lfHeight > 0)
                            cn_lf.lfHeight -= 1;
                        if (!cn_small)
                            cn_small = CreateFontIndirect(&cn_lf);
                        SendMessage(cn_btn, WM_SETFONT,
                                    (WPARAM)cn_small, MAKELPARAM(true, 0));
                    }
                }
            }
            sfree(escaped);
            break;
          case CTRL_LISTBOX:
            num_ids = 2;
            escaped = shortcut_escape(ctrl->label,
                                      ctrl->listbox.shortcut);
            shortcuts[nshortcuts++] = ctrl->listbox.shortcut;
            if (ctrl->listbox.draglist) {
                data = snew(struct prefslist);
                num_ids = 4;
                prefslist(data, &pos, ctrl->listbox.height, escaped,
                          base_id, base_id+1, base_id+2, base_id+3);
                shortcuts[nshortcuts++] = 'u';   /* Up */
                shortcuts[nshortcuts++] = 'd';   /* Down */
            } else if (ctrl->listbox.height == 0) {
                /* Drop-down list. */
                if (ctrl->listbox.percentwidth == 100) {
                    staticddlbig(&pos, escaped,
                                 base_id, base_id+1);
                } else {
                    staticddl(&pos, escaped, base_id,
                              base_id+1, ctrl->listbox.percentwidth);
                }
            } else {
                /* Ordinary list. */
                listbox(&pos, escaped, base_id, base_id+1,
                        ctrl->listbox.height, ctrl->listbox.multisel,
                        ctrl->listbox.ruledlines,
                        ctrl->listbox.hostportcols);
            }
            if (ctrl->listbox.ncols) {
                /*
                 * This method of getting the box width is a bit of
                 * a hack; we'd do better to try to retrieve the
                 * actual width in dialog units from doctl() just
                 * before MapDialogRect. But that's going to be no
                 * fun, and this should be good enough accuracy.
                 */
                int width = cp->width * ctrl->listbox.percentwidth;
                int *tabarray;
                int i, percent;

                tabarray = snewn(ctrl->listbox.ncols-1, int);
                percent = 0;
                for (i = 0; i < ctrl->listbox.ncols-1; i++) {
                    percent += ctrl->listbox.percentages[i];
                    tabarray[i] = width * percent / 10000;
                }
                SendDlgItemMessage(cp->hwnd, base_id+1, LB_SETTABSTOPS,
                                   ctrl->listbox.ncols-1, (LPARAM)tabarray);
                sfree(tabarray);
            }
            sfree(escaped);
            break;
          case CTRL_FILESELECT:
            escaped = shortcut_escape(ctrl->label, ctrl->fileselect.shortcut);
            shortcuts[nshortcuts++] = ctrl->fileselect.shortcut;
            num_ids = 3;
            if (!ctrl->fileselect.just_button) {
                editbutton(&pos, escaped, base_id, base_id+1,
                           "浏览...", base_id+2);
            } else {
                button(&pos, escaped, base_id+2, false, PUSHBTNHEIGHT);
            }
            sfree(escaped);
            break;
          case CTRL_FONTSELECT:
            num_ids = 3;
            escaped = shortcut_escape(ctrl->label,
                                      ctrl->fontselect.shortcut);
            shortcuts[nshortcuts++] = ctrl->fontselect.shortcut;
            statictext(&pos, escaped, 1, base_id);
            staticbtn(&pos, "", base_id+1, "修改...", base_id+2);
            data = fontspec_new_default();
            sfree(escaped);
            break;
          default:
            unreachable("bad control type in winctrl_layout");
        }

        /* Translate the original align_id_relative of -1 into n-1 */
        if (align_id_relative < 0)
            align_id_relative += num_ids;

        /*
         * Create a `struct winctrl' for this control, and advance
         * the dialog ID counter, if it's actually been created
         * (and isn't tabdelayed).
         */
        if (pos.hwnd) {
            struct winctrl *c = snew(struct winctrl);

            c->ctrl = ctrl;
            c->base_id = actual_base_id;
            c->align_id = c->base_id + align_id_relative;
            c->num_ids = num_ids;
            c->data = data;
            memcpy(c->shortcuts, shortcuts, sizeof(shortcuts));
            winctrl_add(wc, c);
            winctrl_add_shortcuts(dp, c);
            if (actual_base_id == base_id)
                base_id += num_ids;

            if (ctrl->align_next_to) {
                /*
                 * Implement align_next_to by looking at the y extents
                 * of the two controls now that both are created, and
                 * moving one or the other downwards so that they're
                 * centred on a common horizontal line.
                 */
                LONG mid2 = 0;
                for (dlgcontrol *thisctrl = ctrl; thisctrl;
                     thisctrl = thisctrl->align_next_to) {
                    struct winctrl *thisc = winctrl_findbyctrl(wc, thisctrl);
                    assert(thisc);

                    HWND win = GetDlgItem(pos.hwnd, thisc->align_id);
                    assert(win);

                    RECT rect;
                    if (!GetWindowRect(win, &rect))
                        continue;
                    if (mid2 < rect.top + rect.bottom)
                        mid2 = rect.top + rect.bottom;
                }

                for (dlgcontrol *thisctrl = ctrl; thisctrl;
                     thisctrl = thisctrl->align_next_to) {
                    struct winctrl *thisc = winctrl_findbyctrl(wc, thisctrl);
                    assert(thisc);

                    HWND win = GetDlgItem(pos.hwnd, thisc->align_id);
                    assert(win);

                    RECT rect;
                    if (!GetWindowRect(win, &rect))
                        continue;

                    LONG dy = (mid2 - (rect.top + rect.bottom)) / 2;
                    move_windows(pos.hwnd, thisc->base_id, thisc->num_ids, dy);
                }
            }
        } else {
            sfree(data);
        }

        if (colstart >= 0) {
            /*
             * Update the ypos in all columns crossed by this
             * control.
             */
            int i;
            for (i = colstart; i < colstart+colspan; i++)
                columns[i].ypos = pos.ypos;
        }
    }

    /*
     * We've now finished laying out the controls; so now update
     * the ctlpos and control ID that were passed in, terminate
     * any containing box, and return.
     */
    for (i = 0; i < ncols; i++)
        if (cp->ypos < columns[i].ypos)
            cp->ypos = columns[i].ypos;
    *id = base_id;

    if (s->boxname && *s->boxname)
        endbox(cp);
}

static void winctrl_set_focus(dlgcontrol *ctrl, struct dlgparam *dp,
                              bool has_focus)
{
    if (has_focus) {
        if (dp->focused)
            dp->lastfocused = dp->focused;
        dp->focused = ctrl;
    } else if (!has_focus && dp->focused == ctrl) {
        dp->lastfocused = dp->focused;
        dp->focused = NULL;
    }
}

dlgcontrol *dlg_last_focused(dlgcontrol *ctrl, dlgparam *dp)
{
    return dp->focused == ctrl ? dp->lastfocused : dp->focused;
}

/*
 * The dialog-box procedure calls this function to handle Windows
 * messages on a control we manage.
 */
/*
 * Enable or disable a control, looking up its Windows handle by
 * matching the dlgcontrol pointer against the instantiated controls.
 */
void dlg_set_ctrl_enabled(dlgparam *dp, dlgcontrol *ctrl, bool enabled)
{
    if (!ctrl)
        return;

    for (int j = 0; j < dp->nctrltrees; j++) {
        for (int i = 0; ; i++) {
            struct winctrl *c = winctrl_findbyindex(dp->controltrees[j], i);
            if (!c)
                break;
            if (c->ctrl == ctrl) {
                HWND hwnd = GetDlgItem(dp->hwnd, c->base_id);
                if (hwnd)
                    EnableWindow(hwnd, enabled);
                return;
            }
        }
    }
}

/*
 * cn: 按控件指针找到它的基 ID（供自定义绘制 / 样式调整使用）。
 * 返回 -1 表示该控件当前不存在（例如它所属的面板未被显示）。
 */
int dlg_get_ctrl_base_id(dlgparam *dp, dlgcontrol *ctrl)
{
    if (!ctrl)
        return -1;

    for (int j = 0; j < dp->nctrltrees; j++) {
        for (int i = 0; ; i++) {
            struct winctrl *c = winctrl_findbyindex(dp->controltrees[j], i);
            if (!c)
                break;
            if (c->ctrl == ctrl)
                return c->base_id;
        }
    }
    return -1;
}

/*
 * cn: 设置页跳转。返回 false 表示当前对话框不是带分类树的那种
 * （或找不到该 pathname），调用方应据此决定是否提示。
 */
bool dlg_navigate_to(dlgparam *dp, const char *pathname)
{
    if (!dp->navigate_to_path)
        return false;
    return dp->navigate_to_path(dp, pathname);
}

/*
 * cn: 「弱化」按钮绘制。
 *
 * 需求要的是「填齐主机名和端口之前按钮显示为不可用，但点它仍要弹
 * 提示」。Windows 上 EnableWindow(FALSE) 会让按钮彻底收不到点击，
 * 两件事没法共存，所以这里用自绘子类把文字画灰，控件本身保持可用。
 *
 * 状态存在按钮的窗口属性里，切换时只需改属性并让按钮重画。
 */
#define CN_MUTED_PROP "cn_muted_button"

/*
 * cn: 「停止态」按钮 —— 操作进行中，触点按钮的文案已改成「停止」，
 * 再给它换个文字颜色，以便和正常的「连接 / 文件传输」一眼分开
 * （2026-12-04 主人要求「改文字颜色」）。
 *
 * 复用同一套自绘子类，只是多认一个属性、多一种配色。红色够深，
 * 深色主题与浅色主题上都看得清。
 */
#define CN_STOP_PROP "cn_stop_button"
#define CN_STOP_TEXT_COLOR  RGB(192, 32, 32)

static LRESULT CALLBACK cn_muted_button_subclass(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclass_id, DWORD_PTR ref_data)
{
    switch (msg) {
      case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r;
        wchar_t text[128];
        bool muted = GetProp(hwnd, CN_MUTED_PROP) != NULL;
        bool stopping = GetProp(hwnd, CN_STOP_PROP) != NULL;
        bool disabled = !IsWindowEnabled(hwnd);
        UINT state = SendMessage(hwnd, BM_GETSTATE, 0, 0);
        bool pressed = (state & BST_PUSHED) != 0;
        HGDIOBJ oldfont;
        COLORREF textcol;
        int saveddc;

        GetClientRect(hwnd, &r);
        GetWindowTextW(hwnd, text, lenof(text));

        /* 背景：按下时用高光，否则用标准按钮脸。 */
        FillRect(hdc, &r, GetSysColorBrush(
                     pressed ? COLOR_3DSHADOW : COLOR_BTNFACE));

        /* 边框：让按钮看起来仍是个可点的按钮。 */
        DrawEdge(hdc, &r, pressed ? EDGE_SUNKEN : EDGE_RAISED,
                 BF_RECT | BF_MIDDLE);

        /* 停止态优先级最高：它就是当前最该被看见的那个按钮。 */
        textcol = stopping ? CN_STOP_TEXT_COLOR :
            disabled ? GetSysColor(COLOR_GRAYTEXT) :
            muted ? GetSysColor(COLOR_GRAYTEXT) :
            GetSysColor(COLOR_BTNTEXT);

        saveddc = SaveDC(hdc);
        oldfont = SelectObject(hdc, (HGDIOBJ)SendMessage(
                                   hwnd, WM_GETFONT, 0, 0));
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, textcol);
        if (pressed) {                 /* 按下时文字轻微位移 */
            r.left += 1; r.right += 1;
            r.top += 1; r.bottom += 1;
        }
        DrawTextW(hdc, text, -1, &r,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldfont);
        RestoreDC(hdc, saveddc);

        EndPaint(hwnd, &ps);
        return 0;
      }

      case WM_ERASEBKGND:
        /* WM_PAINT 已经整块重画，不必再擦一次以免闪烁。 */
        return TRUE;

      case WM_LBUTTONDOWN:
      case WM_LBUTTONUP:
      case WM_MOUSELEAVE: {
        /*
         * 只接管重绘，命令仍交给默认过程派发，这样 BN_CLICKED
         * 照常到达对话框，处理器能弹提示。
         */
        LRESULT ret = DefSubclassProc(hwnd, msg, wParam, lParam);
        InvalidateRect(hwnd, NULL, FALSE);
        return ret;
      }

      case WM_NCDESTROY:
        RemoveProp(hwnd, CN_MUTED_PROP);
        RemoveWindowSubclass(hwnd, cn_muted_button_subclass, subclass_id);
        break;
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

/*
 * cn: 把指定 ID 的按钮设为弱化 / 正常外观。
 * 首次调用时挂上自绘子类；之后只改属性并请求重画。
 */
void dlg_set_button_muted(dlgparam *dp, int base_id, bool muted){
    HWND hwnd;

    if (!dp || !dp->hwnd)
        return;

    hwnd = GetDlgItem(dp->hwnd, base_id);
    if (!hwnd)
        return;

    if (muted)
        SetProp(hwnd, CN_MUTED_PROP, (HANDLE)1);
    else
        RemoveProp(hwnd, CN_MUTED_PROP);

    /* 已挂过子类的按钮会自行重画；没挂的说明是首次，补挂一次。 */
    if (!GetProp(hwnd, "cn_muted_subclassed")) {
        SetWindowSubclass(hwnd, cn_muted_button_subclass, 1, 0);
        SetProp(hwnd, "cn_muted_subclassed", (HANDLE)1);
    }

    InvalidateRect(hwnd, NULL, FALSE);
    UpdateWindow(hwnd);
}

/*
 * cn: 把按钮标成 / 取消「停止态」（红字）。
 *
 * 与 dlg_set_button_muted 同一套自绘子类，只换配色的来源。操作进行中
 * 触发按钮的文字已改成「停止」，再染红以便与正常按钮一眼分开。
 */
void dlg_set_button_stopping(dlgparam *dp, int base_id, bool stopping)
{
    HWND hwnd;

    if (!dp || !dp->hwnd)
        return;

    hwnd = GetDlgItem(dp->hwnd, base_id);
    if (!hwnd)
        return;

    if (stopping)
        SetProp(hwnd, CN_STOP_PROP, (HANDLE)1);
    else
        RemoveProp(hwnd, CN_STOP_PROP);

    /* 与置灰共用同一个子类，挂过一次就不必再挂。 */
    if (!GetProp(hwnd, "cn_muted_subclassed")) {
        SetWindowSubclass(hwnd, cn_muted_button_subclass, 1, 0);
        SetProp(hwnd, "cn_muted_subclassed", (HANDLE)1);
    }

    InvalidateRect(hwnd, NULL, FALSE);
    UpdateWindow(hwnd);
}

/*
 * cn: 按 base_id 显示 / 隐藏控件。
 *
 * 布局是在创建控件时一次性算好的，隐藏后留下的空位不会自动被别的
 * 控件填补 —— 会话页的按钮排布本来就是按「同一列里上下叠放」设计，
 * 所以直接 ShowWindow 即可满足需求，不必重排。
 */
void dlg_set_ctrl_visible(dlgparam *dp, int base_id, bool visible)
{
    HWND hwnd;

    if (!dp || !dp->hwnd)
        return;
    hwnd = GetDlgItem(dp->hwnd, base_id);
    if (hwnd)
        ShowWindow(hwnd, visible ? SW_SHOW : SW_HIDE);
}

/*
 * cn: 只改宽度，左上角与高度保持不变。
 *
 * 隐藏控件的场景里（会话页的「密钥」按钮只在 SSH 下显示），它右边的
 * 空白不会自动被谁吃掉，需要显式让邻居变宽。用 SWP_NOMOVE 保证位置
 * 不动，调用方负责算好右边界。
 */
/*
 * cn: 一个 dlgcontrol 在 Win32 层可能对应多个连续 dialog id（见
 * platform.h 里 winctrl 的 base_id / num_ids 说明）。输入框就是典型：
 * base_id 是那块 id 的起点，真正显示文字的 Edit 往往在 base_id + 1。
 * 因此量尺寸不能只看 base_id，要在整块里挑出真正的那个窗口。
 *
 * 挑选规则：在 [base_id, base_id + num_ids) 范围内找可见且宽度最大的
 * 子窗口 —— 标签比输入框窄，装饰性控件更窄，取最宽的那个即主体。
 */
static HWND cn_ctrl_pick_hwnd(dlgparam *dp, dlgcontrol *ctrl, int *base_out)
{
    struct winctrl *wc;

    if (!dp || !dp->hwnd || !ctrl)
        return NULL;
    wc = winctrl_findbyctrl(dp->controltrees[0], ctrl);
    if (!wc)
        return NULL;
    if (base_out)
        *base_out = wc->base_id;

    {
        HWND best = NULL;
        int bestw = -1;

        for (int i = 0; i < wc->num_ids; i++) {
            HWND h = GetDlgItem(dp->hwnd, wc->base_id + i);
            RECT r;
            if (!h || !GetWindowRect(h, &r))
                continue;
            int w = r.right - r.left;
            if (w > bestw) {
                bestw = w;
                best = h;
            }
        }
        return best;
    }
}

void dlg_set_ctrl_width(dlgparam *dp, dlgcontrol *ctrl, int width)
{
    HWND hwnd;
    RECT r;

    if (!dp || !dp->hwnd || !ctrl || width <= 0)
        return;
    hwnd = cn_ctrl_pick_hwnd(dp, ctrl, NULL);
    if (!hwnd || !GetWindowRect(hwnd, &r))
        return;
    SetWindowPos(hwnd, NULL, 0, 0, width, r.bottom - r.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

int dlg_get_ctrl_width(dlgparam *dp, dlgcontrol *ctrl)
{
    HWND hwnd;
    RECT r;

    if (!dp || !dp->hwnd || !ctrl)
        return -1;
    hwnd = cn_ctrl_pick_hwnd(dp, ctrl, NULL);
    if (!hwnd || !GetWindowRect(hwnd, &r))
        return -1;
    return r.right - r.left;
}

int dlg_get_ctrl_left(dlgparam *dp, dlgcontrol *ctrl)
{
    HWND hwnd;
    RECT r;
    POINT pt;

    if (!dp || !dp->hwnd || !ctrl)
        return -1;
    hwnd = cn_ctrl_pick_hwnd(dp, ctrl, NULL);
    if (!hwnd || !GetWindowRect(hwnd, &r))
        return -1;
    pt.x = r.left;
    pt.y = r.top;
    if (!ScreenToClient(dp->hwnd, &pt))
        return -1;
    return pt.x;
}

/*
 * cn: 密码框的明文 / 掩码切换。
 *
 * ES_PASSWORD 样式决定了「有没有掩码」这件事本身，但真正画哪个字符
 * 由 EM_SETPASSWORDCHAR 说了算：字符设成 0 就是明文，恢复成原值又是
 * 掩码。这样切换不用重建控件，文本、光标、选中区全都原地保留。
 *
 * 原掩码字符不硬编码，切明文时先把它存进窗口属性，恢复时原样塞回。
 * 理由：ES_PASSWORD 建出来的默认字符各版本不一（本机实测 0x25CF，圆点），
 * 自己编一个常量会让恢复后的观感跟新建控件对不上。
 *
 * 消息必须走 W 版。这是本项目反复踩到的同一个坑：控件是 CreateWindowExW
 * 建出来的 Unicode 窗口，用 A 版 SendMessage 发 EM_GETPASSWORDCHAR 会把
 * 0x25CF 读成 0x25（宽字符被截成高字节），存下来再塞回去，密码框就变成
 * 一排百分号。实测就是这样发现的。
 */
#define CN_PASSWORD_MASK_PROP L"cn_pwmask"

void dlg_editbox_set_plain(dlgparam *dp, dlgcontrol *ctrl, bool plain)
{
    HWND hwnd;
    HANDLE saved;

    if (!dp || !dp->hwnd || !ctrl)
        return;
    hwnd = cn_ctrl_pick_hwnd(dp, ctrl, NULL);
    if (!hwnd)
        return;

    if (plain) {
        WPARAM mask = SendMessageW(hwnd, EM_GETPASSWORDCHAR, 0, 0);
        if (mask) {
            SetPropW(hwnd, CN_PASSWORD_MASK_PROP,
                     (HANDLE)(ULONG_PTR)mask);
            SendMessageW(hwnd, EM_SETPASSWORDCHAR, 0, 0);
        }
    } else {
        /*
         * 没存过原值就什么都不做：控件刚建出来本来就是掩码态，而
         * EM_SETPASSWORDCHAR 传 0 恰恰是「取消掩码」，硬塞过去反而
         * 会把一个新建的密码框变成明文。
         */
        saved = GetPropW(hwnd, CN_PASSWORD_MASK_PROP);
        if (saved) {
            SendMessageW(hwnd, EM_SETPASSWORDCHAR,
                         (WPARAM)(ULONG_PTR)saved, 0);
            RemovePropW(hwnd, CN_PASSWORD_MASK_PROP);
        }
    }
    InvalidateRect(hwnd, NULL, TRUE);
}

/*
 * cn: 取控件底层窗口句柄。
 *
 * 密码框要在框内嵌自绘图标，而 config.c 手里只有 dlgcontrol 指针，
 * cn_ctrl_pick_hwnd 又是本文件的 static，所以开这么一个薄壳子。
 * 找不到窗口（控件已随切页销毁）时返回 NULL，调用方自己判空。
 */
HWND dlg_ctrl_get_hwnd(dlgparam *dp, dlgcontrol *ctrl)
{
    return cn_ctrl_pick_hwnd(dp, ctrl, NULL);
}

void dlg_update_apply_buttons(dlgparam *dp)
{
    if (!dp->ctrlbox || !dp->track_changes)
        return;

    /* cn: the button reflects a live comparison against the baseline
     * snapshot, so undoing a change (or re-typing the original value)
     * disables it again. */
    bool changed = dp->baseline && !conf_equal(dp->baseline, dp->data);
    dlg_set_ctrl_enabled(dp, dp->ctrlbox->apply_button, changed);
    dlg_set_ctrl_enabled(dp, dp->ctrlbox->undo_button, dp->nundo > 0);
}

bool dlg_has_unsaved_changes(dlgparam *dp)
{
    /* cn: live comparison as well, so closing after reverting every
     * change does not prompt. */
    return dp->track_changes && dp->baseline &&
        !conf_equal(dp->baseline, dp->data);
}

void dlg_mark_clean(dlgparam *dp)
{
    for (int i = 0; i < dp->nundo; i++)
        conf_free(dp->undo_stack[i]);
    dp->nundo = 0;
    dp->dirty = false;
    dp->last_change_ctrl = NULL;
    /* cn: rebase the pristine snapshot, so the next change list is
     * relative to what was just saved. */
    if (dp->baseline) {
        conf_free(dp->baseline);
        dp->baseline = conf_copy((Conf *)dp->data);
    }
    dlg_update_apply_buttons(dp);
}

bool dlg_undo_change(dlgparam *dp)
{
    if (!dp->track_changes || dp->nundo <= 0)
        return false;

    Conf *prev = dp->undo_stack[--dp->nundo];
    conf_copy_into((Conf *)dp->data, prev);
    conf_free(prev);

    dp->last_change_ctrl = NULL;
    dp->dirty = (dp->nundo > 0);

    dlg_refresh(NULL, dp);
    dlg_update_apply_buttons(dp);
    return true;
}

/*
 * Called just before an EVENT_VALCHANGE reaches a control's handler,
 * i.e. while the settings still hold the value the edit is about to
 * replace. Snapshot that value so "Undo" can restore it. Repeated
 * edits of the same control are merged into one history step.
 */
static void dlg_note_change(dlgparam *dp, dlgcontrol *ctrl)
{
    if (!dp->track_changes)
        return;

    if (dp->last_change_ctrl != ctrl && dp->nundo < 100) {
        if (dp->nundo == dp->undosize) {
            dp->undosize = dp->undosize ? dp->undosize * 2 : 16;
            dp->undo_stack = sresize(dp->undo_stack, dp->undosize, Conf *);
        }
        dp->undo_stack[dp->nundo++] = conf_copy((Conf *)dp->data);
    }

    dp->last_change_ctrl = ctrl;
    dp->dirty = true;
}

static void dlg_send_event(dlgcontrol *ctrl, dlgparam *dp, int event)
{
    if (event == EVENT_VALCHANGE)
        dlg_note_change(dp, ctrl);
    ctrl->handler(ctrl, dp, dp->data, event);
    /* cn: recompute the dirty-gated buttons AFTER the handler has
     * applied the change to the Conf, so the live comparison is not
     * one step behind. */
    dlg_update_apply_buttons(dp);
}

bool winctrl_handle_command(struct dlgparam *dp, UINT msg,
                            WPARAM wParam, LPARAM lParam)
{
    struct winctrl *c;
    dlgcontrol *ctrl;
    int i, id;
    bool ret;
    static UINT draglistmsg = WM_NULL;

    /*
     * Filter out pointless window messages. Our interest is in
     * WM_COMMAND and the drag list message, and nothing else.
     */
    if (draglistmsg == WM_NULL)
        draglistmsg = RegisterWindowMessage (DRAGLISTMSGSTRING);

    if (msg != draglistmsg && msg != WM_COMMAND && msg != WM_DRAWITEM)
        return false;

    /*
     * Look up the control ID in our data.
     */
    c = NULL;
    for (i = 0; i < dp->nctrltrees; i++) {
        c = winctrl_findbyid(dp->controltrees[i], LOWORD(wParam));
        if (c)
            break;
    }
    if (!c)
        return false;                  /* we have nothing to do */

    if (msg == WM_DRAWITEM) {
        LPDRAWITEMSTRUCT di = (LPDRAWITEMSTRUCT) lParam;

        if (di->CtlType == ODT_LISTBOX) {
            /*
             * Owner-drawn list box: draw the entry text ourselves and
             * rule a thin line under each row, so the list reads like
             * a table.
             */
            HDC hdc = di->hDC;
            RECT r = di->rcItem;
            COLORREF bgcol, fgcol;
            HBRUSH bg;
            wchar_t *text;
            int len;

            if (di->itemID == (UINT)-1)
                return true;           /* nothing to draw */

            len = (int)SendMessageW(di->hwndItem, LB_GETTEXTLEN,
                                    di->itemID, 0);
            if (len < 0)
                return true;
            text = snewn(len + 1, wchar_t);
            SendMessageW(di->hwndItem, LB_GETTEXT, di->itemID,
                         (LPARAM)text);

            if (di->itemState & ODS_SELECTED) {
                bgcol = GetSysColor(COLOR_HIGHLIGHT);
                fgcol = GetSysColor(COLOR_HIGHLIGHTTEXT);
            } else {
                bgcol = GetSysColor(COLOR_WINDOW);
                fgcol = GetSysColor(COLOR_WINDOWTEXT);
            }

            bg = CreateSolidBrush(bgcol);
            FillRect(hdc, &r, bg);
            DeleteObject(bg);

            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, fgcol);

            {
                HFONT font = (HFONT)SendMessage(di->hwndItem,
                                                WM_GETFONT, 0, 0);
                HFONT oldfont = font ? SelectObject(hdc, font) : NULL;

                if (c->ctrl->listbox.hostportcols) {
                    /*
                     * Two-column table: host name on the left and the
                     * port centred in a fixed-width column of its own,
                     * the two separated by a vertical rule.
                     *
                     * The port column is exactly wide enough for five
                     * digits plus a little breathing space on each
                     * side, so it does not shift around with the
                     * length of the port number or of the host name.
                     */
                    int colwidth = hostport_colwidth(hdc);
                    int rule = r.right - colwidth;
                    RECT hr = r, pr = r;
                    wchar_t *tab = text ? wcschr(text, L'\t') : NULL;
                    /*
                     * cn: 目录行的行首画星标文件夹图标（像素数据在
                     * cn-folder-icon.c），文字整体右移让位。目录 id
                     * 由 config.c 从 -1000 往下排（CN_FOLDER_ID_BASE），
                     * 这里用同一魔数识别；普通会话行和「..」返回行
                     * 不受影响。
                     */
                    bool is_folder = ((int)di->itemData <= -1000);
                    int icon_w = 0;

                    if (is_folder) {
                        icon_w = cn_folder_icon_width();
                        cn_folder_icon_draw(hdc, r.left + HOSTPORT_GAP,
                                            r.top + ((r.bottom - r.top) -
                                                     cn_folder_icon_height()) / 2);
                    }

                    if (tab) {
                        *tab = L'\0';  /* split in place */
                        hr.right = rule - HOSTPORT_GAP;
                        /*
                         * 端口格从竖线右侧留一份内边距开始，到行尾
                         * 再留一份结束。两侧边距相等，DT_CENTER 才
                         * 会真正把数字摆在列中央；早先只扣了右侧，
                         * 可用宽度整体右移，数字看着贴着竖线。
                         */
                        pr.left = rule + HOSTPORT_GAP;
                        pr.right = r.right - HOSTPORT_GAP;
                    } else {
                        hr.right = r.right - HOSTPORT_GAP;
                    }

                    hr.left += HOSTPORT_GAP + (icon_w ? icon_w + 2 : 0);
                    DrawTextW(hdc, text, -1, &hr,
                             DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                             DT_NOPREFIX);

                    if (tab) {
                        DrawTextW(hdc, tab + 1, -1, &pr,
                                 DT_CENTER | DT_VCENTER | DT_SINGLELINE |
                                 DT_NOPREFIX);
                    }

                    /*
                     * 本行的竖线段。画在行内（而不是整列补画）是
                     * 为了局部重绘：选中项变化时列表只重绘那几行，
                     * 线若不跟着行走就会在那一行断掉。线的长度也
                     * 只到本行为止，空行里不会留下多余尾巴。
                     */
                    hostport_rule(hdc, r, rule);
                } else {
                    /*
                     * Entries may use tabs to separate columns;
                     * expand them the way the list box's tab stops
                     * would.
                     */
                    RECT tr = r;
                    tr.left += 2;
                    tr.right -= 2;
                    DrawTextW(hdc, text, len, &tr,
                             DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                             DT_EXPANDTABS | DT_NOPREFIX);
                }

                if (oldfont)
                    SelectObject(hdc, oldfont);
            }
            sfree(text);

            /*
             * The rule itself: one pixel at the bottom of the row,
             * in a light grey that reads as a table divider without
             * competing with the text. Skip it on the selected row so
             * the highlight stays clean.
             */
            if (!(di->itemState & ODS_SELECTED)) {
                HPEN pen = CreatePen(PS_SOLID, 1, RGB(208, 208, 208));
                HPEN oldpen = SelectObject(hdc, pen);
                MoveToEx(hdc, r.left, r.bottom - 1, NULL);
                LineTo(hdc, r.right, r.bottom - 1);
                SelectObject(hdc, oldpen);
                DeleteObject(pen);
            }

            return true;
        }

        /*
         * Owner-draw request for a panel title.
         */
        HDC hdc = di->hDC;
        RECT r = di->rcItem;
        SIZE s;
        HBRUSH bg;
        HFONT oldfont, boldfont = NULL;
        LOGFONT lf;

        SetMapMode(hdc, MM_TEXT);      /* ensure logical units == pixels */

        /* 灰底标题条 */
        bg = CreateSolidBrush(RGB(96, 96, 96));
        FillRect(hdc, &r, bg);
        DeleteObject(bg);

        /* 由当前字体派生加粗版本，避免硬编码字号 */
        oldfont = (HFONT)GetCurrentObject(hdc, OBJ_FONT);
        if (oldfont && GetObject(oldfont, sizeof(lf), &lf)) {
            lf.lfWeight = FW_BOLD;
            boldfont = CreateFontIndirect(&lf);
            if (boldfont)
                SelectObject(hdc, boldfont);
        }

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 255));
        /*
         * cn: c->data 是 UTF-8。标题条是自绘的，GetTextExtentPoint32 /
         * TextOut 的 A 版会按进程代码页（本机 936）解释这些字节，中文
         * 就成了乱码方块，所以这里转宽字符走 W 版量尺寸与绘制。
         */
        {
            wchar_t *wtext = cn_w((const char *)c->data);
            int wlen = (int)wcslen(wtext);
            GetTextExtentPoint32W(hdc, wtext, wlen, &s);
            DrawEdge(hdc, &r, EDGE_ETCHED, BF_ADJUST | BF_RECT);
            TextOutW(hdc,
                     r.left + (r.right-r.left-s.cx)/2,
                     r.top + (r.bottom-r.top-s.cy)/2,
                     wtext, wlen);
            sfree(wtext);
        }

        if (boldfont) {
            SelectObject(hdc, oldfont);
            DeleteObject(boldfont);
        }

        return true;
    }

    ctrl = c->ctrl;
    id = LOWORD(wParam) - c->base_id;

    if (!ctrl || !ctrl->handler)
        return false;                  /* nothing we can do here */

    /*
     * From here on we do not issue `return' statements until the
     * very end of the dialog box: any event handler is entitled to
     * ask for a colour selector, so we _must_ always allow control
     * to reach the end of this switch statement so that the
     * subsequent code can test dp->coloursel_wanted().
     */
    ret = false;
    dp->coloursel_wanted = false;

    /*
     * Now switch on the control type and the message.
     */
    switch (ctrl->type) {
      case CTRL_EDITBOX:
        if (msg == WM_COMMAND && !ctrl->editbox.has_list &&
            (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == EN_SETFOCUS);
        if (msg == WM_COMMAND && ctrl->editbox.has_list &&
            (HIWORD(wParam)==CBN_SETFOCUS || HIWORD(wParam)==CBN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == CBN_SETFOCUS);

        if (msg == WM_COMMAND && !ctrl->editbox.has_list &&
            HIWORD(wParam) == EN_CHANGE)
            dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
        if (msg == WM_COMMAND &&
            ctrl->editbox.has_list) {
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                int index, len;
                wchar_t *text;

                index = SendDlgItemMessageW(dp->hwnd, c->base_id+1,
                                            CB_GETCURSEL, 0, 0);
                len = SendDlgItemMessageW(dp->hwnd, c->base_id+1,
                                          CB_GETLBTEXTLEN, index, 0);
                text = snewn(len+1, wchar_t);
                SendDlgItemMessageW(dp->hwnd, c->base_id+1, CB_GETLBTEXT,
                                    index, (LPARAM)text);
                SetDlgItemTextW(dp->hwnd, c->base_id+1, text);
                sfree(text);
                dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
            } else if (HIWORD(wParam) == CBN_EDITCHANGE) {
                dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
            } else if (HIWORD(wParam) == CBN_KILLFOCUS) {
                dlg_send_event(ctrl, dp, EVENT_REFRESH);
            }

        }
        break;
      case CTRL_RADIO:
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        /*
         * We sometimes get spurious BN_CLICKED messages for the
         * radio button that is just about to _lose_ selection, if
         * we're switching using the arrow keys. Therefore we
         * double-check that the button in wParam is actually
         * checked before generating an event.
         */
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_CLICKED ||
             HIWORD(wParam) == BN_DOUBLECLICKED) &&
            IsDlgButtonChecked(dp->hwnd, LOWORD(wParam))) {
            /*
             * The group is owner-drawn and its appearance depends on
             * which button is checked, so repaint all of it now that
             * the click has moved the selection.
             */
            for (i = 0; i < ctrl->radio.nbuttons; i++) {
                HWND button = GetDlgItem(dp->hwnd, c->base_id + 1 + i);
                if (button)
                    InvalidateRect(button, NULL, false);
            }
            dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
        }
        break;
      case CTRL_CHECKBOX:
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_CLICKED ||
             HIWORD(wParam) == BN_DOUBLECLICKED)) {
            dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
        }
        break;
      case CTRL_BUTTON:
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_CLICKED ||
             HIWORD(wParam) == BN_DOUBLECLICKED)) {
            /*
             * cn: 处理器可能已经自己决定了「关窗还是不关」。凡是它
             * 明确认领过的点击，就不能再返回 false —— 一旦返回
             * false，IDCANCEL 这类系统 ID 会被 Windows 对话框管理器
             * 接手直接关窗，处理器拦不住（配置框「退出」按钮正是
             * 这个 ID）。
             */
            dp->action_handled = false;
            dlg_send_event(ctrl, dp, EVENT_ACTION);
            if (dp->action_handled)
                ret = true;
        }
        break;
      case CTRL_LISTBOX:
        if (msg == WM_COMMAND && ctrl->listbox.height != 0 &&
            (HIWORD(wParam)==LBN_SETFOCUS || HIWORD(wParam)==LBN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == LBN_SETFOCUS);
        if (msg == WM_COMMAND && ctrl->listbox.height == 0 &&
            (HIWORD(wParam)==CBN_SETFOCUS || HIWORD(wParam)==CBN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == CBN_SETFOCUS);
        if (msg == WM_COMMAND && id >= 2 &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (ctrl->listbox.draglist) {
            int pret;
            pret = handle_prefslist(c->data, NULL, 0, (msg != WM_COMMAND),
                                    dp->hwnd, wParam, lParam);
            if (pret & 2)
                dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
            ret = pret & 1;
        } else {
            if (msg == WM_COMMAND && HIWORD(wParam) == LBN_DBLCLK) {
                SetCapture(dp->hwnd);
                dlg_send_event(ctrl, dp, EVENT_ACTION);
            } else if (msg == WM_COMMAND && HIWORD(wParam) == LBN_SELCHANGE) {
                dlg_send_event(ctrl, dp, EVENT_SELCHANGE);
            }
        }
        break;
      case CTRL_FILESELECT:
        if (msg == WM_COMMAND && id == 1 &&
            (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == EN_SETFOCUS);
        if (msg == WM_COMMAND && id == 2 &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (msg == WM_COMMAND && id == 1 && HIWORD(wParam) == EN_CHANGE)
            dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
        if (id == 2 &&
            (msg == WM_COMMAND &&
             (HIWORD(wParam) == BN_CLICKED ||
              HIWORD(wParam) == BN_DOUBLECLICKED))) {
            Filename *fn_prev = NULL;
            if (!ctrl->fileselect.just_button) {
                wchar_t *text = GetDlgItemTextW_alloc(dp->hwnd, c->base_id+1);
                if (*text)
                    fn_prev = filename_from_wstr(text);
                sfree(text);
            }

            Filename *fn = request_file(
                dp->hwnd, ctrl->fileselect.title, fn_prev,
                ctrl->fileselect.for_writing, NULL, false,
                ctrl->fileselect.filter);
            if (fn_prev)
                filename_free(fn_prev);

            if (fn) {
                if (!ctrl->fileselect.just_button) {
                    SetDlgItemTextW(dp->hwnd, c->base_id + 1,
                                    filename_to_wstr(fn));
                    dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
                } else {
                    assert(!c->data);
                    c->data = fn;
                    dlg_send_event(ctrl, dp, EVENT_ACTION);
                    c->data = NULL;
                }
                filename_free(fn);
            }
        }
        break;
      case CTRL_FONTSELECT:
        if (msg == WM_COMMAND && id == 2 &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (id == 2 &&
            (msg == WM_COMMAND &&
             (HIWORD(wParam) == BN_CLICKED ||
              HIWORD(wParam) == BN_DOUBLECLICKED))) {
            CHOOSEFONT cf;
            LOGFONT lf;
            HDC hdc;
            FontSpec *fs = (FontSpec *)c->data;

            hdc = GetDC(0);
            lf.lfHeight = -MulDiv(fs->height,
                                  GetDeviceCaps(hdc, LOGPIXELSY), 72);
            ReleaseDC(0, hdc);
            lf.lfWidth = lf.lfEscapement = lf.lfOrientation = 0;
            lf.lfItalic = lf.lfUnderline = lf.lfStrikeOut = 0;
            lf.lfWeight = (fs->isbold ? FW_BOLD : 0);
            lf.lfCharSet = fs->charset;
            lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
            lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
            lf.lfQuality = DEFAULT_QUALITY;
            lf.lfPitchAndFamily = FIXED_PITCH | FF_DONTCARE;
            strncpy(lf.lfFaceName, fs->name,
                    sizeof(lf.lfFaceName) - 1);
            lf.lfFaceName[sizeof(lf.lfFaceName) - 1] = '\0';

            cf.lStructSize = sizeof(cf);
            cf.hwndOwner = dp->hwnd;
            cf.lpLogFont = &lf;
            cf.Flags = (dp->fixed_pitch_fonts ? CF_FIXEDPITCHONLY : 0) |
                CF_FORCEFONTEXIST | CF_INITTOLOGFONTSTRUCT | CF_SCREENFONTS;

            if (ChooseFont(&cf)) {
                fs = fontspec_new(lf.lfFaceName, (lf.lfWeight == FW_BOLD),
                                  cf.iPointSize / 10, lf.lfCharSet);
                dlg_fontsel_set(ctrl, dp, fs);
                fontspec_free(fs);

                dlg_send_event(ctrl, dp, EVENT_VALCHANGE);
            }
        }
        break;
    }

    /*
     * If the above event handler has asked for a colour selector,
     * now is the time to generate one.
     */
    if (dp->coloursel_wanted) {
        static CHOOSECOLOR cc;
        static DWORD custom[16] = { 0 };    /* zero initialisers */
        cc.lStructSize = sizeof(cc);
        cc.hwndOwner = dp->hwnd;
        cc.hInstance = (HWND) hinst;
        cc.lpCustColors = custom;
        cc.rgbResult = RGB(dp->coloursel_result.r,
                           dp->coloursel_result.g,
                           dp->coloursel_result.b);
        cc.Flags = CC_FULLOPEN | CC_RGBINIT;
        if (ChooseColor(&cc)) {
            dp->coloursel_result.r =
                (unsigned char) (cc.rgbResult & 0xFF);
            dp->coloursel_result.g =
                (unsigned char) (cc.rgbResult >> 8) & 0xFF;
            dp->coloursel_result.b =
                (unsigned char) (cc.rgbResult >> 16) & 0xFF;
            dp->coloursel_result.ok = true;
        } else
            dp->coloursel_result.ok = false;
        dlg_send_event(ctrl, dp, EVENT_CALLBACK);
    }

    return ret;
}

/*
 * This function can be called to produce context help on a
 * control. Returns true if it has actually launched some help.
 */
bool winctrl_context_help(struct dlgparam *dp, HWND hwnd, int id)
{
    int i;
    struct winctrl *c;

    /*
     * Look up the control ID in our data.
     */
    c = NULL;
    for (i = 0; i < dp->nctrltrees; i++) {
        c = winctrl_findbyid(dp->controltrees[i], id);
        if (c)
            break;
    }
    if (!c)
        return false;                  /* we have nothing to do */

    /*
     * This is the Windows front end, so we're allowed to assume
     * `helpctx' is a context string.
     */
    if (!c->ctrl || !c->ctrl->helpctx)
        return false;            /* no help available for this ctrl */

    launch_help(hwnd, c->ctrl->helpctx);
    return true;
}

/*
 * Now the various functions that the platform-independent
 * mechanism can call to access the dialog box entries.
 */

static struct winctrl *dlg_findbyctrl(struct dlgparam *dp, dlgcontrol *ctrl)
{
    int i;

    for (i = 0; i < dp->nctrltrees; i++) {
        struct winctrl *c = winctrl_findbyctrl(dp->controltrees[i], ctrl);
        if (c)
            return c;
    }
    return NULL;
}

bool dlg_is_visible(dlgcontrol *ctrl, dlgparam *dp)
{
    /*
     * In this implementation of the dialog box, we physically
     * uncreate controls that aren't in a visible panel of the config
     * box. So we can tell if a control is visible just by checking if
     * it _exists_.
     */
    return dlg_findbyctrl(dp, ctrl) != NULL;
}

void *dlg_get_platform_window(dlgparam *dp)
{
    return (void *)dp->hwnd;
}

void dlg_radiobutton_set(dlgcontrol *ctrl, dlgparam *dp, int whichbutton)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int i;
    assert(c && c->ctrl->type == CTRL_RADIO);
    CheckRadioButton(dp->hwnd,
                     c->base_id + 1,
                     c->base_id + c->ctrl->radio.nbuttons,
                     c->base_id + 1 + whichbutton);
    /*
     * Owner-drawn buttons do not repaint themselves when their check
     * state changes, and the appearance depends on that state (selected
     * options are drawn in full-strength text, the rest dimmed), so
     * invalidate the whole group.
     */
    for (i = 0; i < c->ctrl->radio.nbuttons; i++) {
        HWND button = GetDlgItem(dp->hwnd, c->base_id + 1 + i);
        if (button)
            InvalidateRect(button, NULL, false);
    }
}

int dlg_radiobutton_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int i;
    assert(c && c->ctrl->type == CTRL_RADIO);
    for (i = 0; i < c->ctrl->radio.nbuttons; i++)
        if (IsDlgButtonChecked(dp->hwnd, c->base_id + 1 + i))
            return i;
    unreachable("未选中任何单选按钮（内部错误）");
}

void dlg_checkbox_set(dlgcontrol *ctrl, dlgparam *dp, bool checked)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_CHECKBOX);
    CheckDlgButton(dp->hwnd, c->base_id, checked);
}

bool dlg_checkbox_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_CHECKBOX);
    return 0 != IsDlgButtonChecked(dp->hwnd, c->base_id);
}

void dlg_editbox_set(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    /* cn: 仓库内部字符串一律 UTF-8，直接走上游的 utf8 变体。 */
    dlg_editbox_set_utf8(ctrl, dp, text);
}

void dlg_editbox_set_utf8(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);
    wchar_t *wtext = dup_mb_to_wc(CP_UTF8, text);
    SetDlgItemTextW(dp->hwnd, c->base_id+1, wtext);
    sfree(wtext);
}

char *dlg_editbox_get(dlgcontrol *ctrl, dlgparam *dp)
{
    /* cn: 读回来也按 UTF-8 交付，和内部约定一致。 */
    return dlg_editbox_get_utf8(ctrl, dp);
}

char *dlg_editbox_get_utf8(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);
    wchar_t *wtext = GetDlgItemTextW_alloc(dp->hwnd, c->base_id+1);
    char *text = dup_wc_to_mb(CP_UTF8, wtext, "");
    sfree(wtext);
    return text;
}

void dlg_editbox_select_range(dlgcontrol *ctrl, dlgparam *dp,
                              size_t start, size_t len)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, EM_SETSEL, start, start+len);
}

/*
 * Subclass for the EDIT child of a combo box. When the EDIT is
 * read-only, a click on the typing area would otherwise just place
 * the caret and do nothing, which makes the control feel dead
 * everywhere except the drop-down arrow. Forwarding the click to the
 * combo box as a request to open the list makes the whole control
 * behave like the arrow.
 */
static LRESULT CALLBACK readonly_combo_edit_subclass(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclass_id, DWORD_PTR ref_data)
{
    LRESULT ret = DefSubclassProc(hwnd, msg, wParam, lParam);

    if (msg == WM_LBUTTONDOWN &&
        (GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_READONLY))
        SendMessageW(GetParent(hwnd), CB_SHOWDROPDOWN, TRUE, 0);

    return ret;
}

void dlg_editbox_set_readonly(dlgcontrol *ctrl, dlgparam *dp, bool readonly)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);

    HWND wnd = GetDlgItem(dp->hwnd, c->base_id+1);
    HWND target = wnd;

    if (c->ctrl->editbox.has_list) {
        /*
         * A combo box is not itself an EDIT control; the typing area
         * is a child EDIT window, and EM_SETREADONLY sent to the
         * combo box does nothing. A non-editable combo box
         * (CBS_DROPDOWNLIST) has no such child, in which case there
         * is nothing to do.
         */
        target = FindWindowEx(wnd, NULL, "EDIT", NULL);
    }
    if (target) {
        SendMessage(target, EM_SETREADONLY, readonly ? TRUE : FALSE, 0);
        if (readonly && c->ctrl->editbox.has_list)
            SetWindowSubclass(target, readonly_combo_edit_subclass, 1, 0);
    }
}

/*
 * cn: 只接受 ASCII 的输入框子类（主机名 / 用户名）。
 *
 * 为什么不修消息循环而是挡输入：配置框走的是 ShinyDialogBox 的
 * GetMessage/DispatchMessage（无后缀、文件未定义 UNICODE，即 A 版），
 * 非 ASCII 字符会被按本地代码页拆成多个字节、逐字节送成 WM_CHAR，
 * Unicode 编辑框再逐字节当字符插入，显示成「ÓÐ」「£¬」这类乱码。
 * 主机名和用户名本来也不该出现中文，直接在入口挡掉最省事，也和
 * 端口框「只收数字」是同一套做法。
 *
 * 控制字符（退格、删除、Tab、回车等 < 0x20）照常放行，否则连退格
 * 都用不了；0x80 及以上（中文、全角标点）一律吞掉。
 */
static LRESULT CALLBACK ascii_edit_subclass(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclass_id, DWORD_PTR ref_data)
{
    if (msg == WM_CHAR || msg == WM_IME_CHAR) {
        if (wParam >= 0x80)
            return 0;
    }

    if (msg == WM_PASTE) {
        /*
         * 剪贴板里可能带着中文。读出来过滤，只把 ASCII 部分插进去；
         * 拿不到文本就吞掉这一下，别让默认处理把非 ASCII 糊进来。
         * 换行这类控制字符在单行框里没有意义，一并剔掉。
         */
        wchar_t *text = NULL;
        HGLOBAL clipdata = NULL;

        if (OpenClipboard(hwnd)) {
            clipdata = GetClipboardData(CF_UNICODETEXT);
            if (clipdata) {
                wchar_t *p = GlobalLock(clipdata);
                if (p) {
                    text = snewn(wcslen(p) + 1, wchar_t);
                    wcscpy(text, p);
                    GlobalUnlock(clipdata);
                }
            }
            CloseClipboard();
        }
        if (text) {
            size_t i, j = 0;
            for (i = 0; text[i]; i++)
                if ((unsigned)text[i] < 0x80 &&
                    text[i] != '\r' && text[i] != '\n')
                    text[j++] = text[i];
            text[j] = 0;
            if (j > 0)
                SendMessageW(hwnd, EM_REPLACESEL, TRUE, (LPARAM)text);
            sfree(text);
        }
        return 0;
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

/*
 * cn: 端口框的数字过滤器，挂在 combo box 内部那个 EDIT 子窗口上。
 *
 * 只负责拦非数字字符；位数上限完全交给 EM_SETLIMITTEXT（见
 * dlg_editbox_set_digit_limit），由 EDIT 控件自己按硬上限掐。
 *
 * 别在 subclass 里再判断位数：之前把上限塞进 ref_data，跟硬上限
 * 脱节（硬上限已是 5，subclass 还按 3 掐）；而在这里 SendMessage
 * 读 EM_GETLIMITTEXT 会重入 subclass 导致栈溢出崩溃。容量判断统一
 * 由控件做，这里只管字符合法性。
 */
static LRESULT CALLBACK digit_edit_subclass(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclass_id, DWORD_PTR ref_data)
{
    /*
     * 组合框里选中列表项会走 WM_SETTEXT 把「自定义」这类非数字文本
     * 塞进编辑区。那是界面自己写的，不是用户输入，照原样放行，交给
     * config_port_handler 去判断；否则用户连「自定义」都看不到。
     */
    if (msg == WM_SETTEXT)
        return DefSubclassProc(hwnd, msg, wParam, lParam);

    if (msg == WM_CHAR) {
        /* 退格、删除、Tab、回车、Esc、方向键等控制字符照常处理；
         * 数字交给 EDIT 自己按 EM_SETLIMITTEXT 硬上限掐。 */
        if (!(wParam >= '0' && wParam <= '9') && wParam >= 32)
            return 0;                       /* 非数字的可打印字符：吞掉 */

        /*
         * cn: combo 内部 EDIT 的原始窗口过程会在某些状态下拒收普通
         * 按键（实测第 4 位 WM_CHAR 进了 subclass，默认处理后文本不
         * 变），而 WM_SETTEXT 不受影响。这里在默认处理没生效时自己
         * 把字符插进插入点；SetWindowText 会发 EN_CHANGE 让 combo
         * 翻译成 CBN_EDITCHANGE，配置处理器照常同步，无需补发。
         */
        {
            wchar_t before[80], after[80];
            int start, end;
            LRESULT r;

            GetWindowTextW(hwnd, before, 80);   /* 默认处理之前 */
            r = DefSubclassProc(hwnd, msg, wParam, lParam);
            GetWindowTextW(hwnd, after, 80);    /* 默认处理之后 */

            if (wcscmp(before, after) == 0 &&
                wParam >= '0' && wParam <= '9') {
                int maxdigits = (int)DefSubclassProc(hwnd, EM_GETLIMITTEXT,
                                                     0, 0);
                SendMessageW(hwnd, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
                if (maxdigits <= 0 ||
                    (int)wcslen(before) - (end - start) + 1 <= maxdigits) {
                    int len = (int)wcslen(before);
                    wchar_t *dst = snewn(len + 2, wchar_t);
                    memcpy(dst, before, start * sizeof(wchar_t));
                    dst[start] = (wchar_t)wParam;
                    memcpy(dst + start + 1, before + end,
                           (len - end) * sizeof(wchar_t));
                    dst[len + 1 - (end - start)] = 0;
                    SetWindowTextW(hwnd, dst);
                    sfree(dst);
                    SendMessageW(hwnd, EM_SETSEL, start + 1, start + 1);
                    /*
                     * cn: SetWindowTextW 不会替 EDIT 重算插入点的可视位置，
                     * 逻辑光标到末尾了，屏幕上仍可能赖在第三位。显式滚动
                     * 到插入点，并让控件重画，光标才跟文本一起走。
                     */
                    SendMessageW(hwnd, EM_SCROLLCARET, 0, 0);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return r;
        }
    }

    if (msg == WM_PASTE) {
        /*
         * 读 CF_UNICODETEXT：GlobalLock 拿到的内存属于剪贴板，不能
         * sfree，先拷到自己的缓冲区再筛。拿不到就吞掉这一下，避免
         * 默认处理把非数字内容糊进来。
         */
        wchar_t *text = NULL;
        HGLOBAL clipdata = NULL;

        if (OpenClipboard(hwnd)) {
            clipdata = GetClipboardData(CF_UNICODETEXT);
            if (clipdata) {
                wchar_t *p = GlobalLock(clipdata);
                if (p) {
                    text = snewn(wcslen(p) + 1, wchar_t);
                    wcscpy(text, p);
                    GlobalUnlock(clipdata);
                }
            }
            CloseClipboard();
        }
        if (text) {
            size_t i, ndigits = 0;
            int start, end, len;
            bool ok = true;
            int maxdigits = (int)DefSubclassProc(hwnd, EM_GETLIMITTEXT, 0, 0);

            for (i = 0; text[i]; i++) {
                if (text[i] < '0' || text[i] > '9') {
                    ok = false;
                    break;
                }
                ndigits++;
            }
            if (maxdigits > 0) {
                SendMessageW(hwnd, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
                len = GetWindowTextLengthW(hwnd);
                if ((size_t)(len - (end - start)) + ndigits > (size_t)maxdigits)
                    ok = false;
            }
            if (ok)
                SendMessageW(hwnd, EM_REPLACESEL, TRUE, (LPARAM)text);
            sfree(text);
        }
        return 0;                           /* 不经默认处理，杜绝二次粘贴 */
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void dlg_editbox_set_digit_limit(dlgcontrol *ctrl, dlgparam *dp, int maxdigits)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);

    HWND wnd = GetDlgItem(dp->hwnd, c->base_id+1);
    HWND target = wnd;

    if (c->ctrl->editbox.has_list)
        target = FindWindowEx(wnd, NULL, "EDIT", NULL);
    if (!target)
        return;

    c->ctrl->editbox.cn_digit_only = true;
    c->ctrl->editbox.cn_max_digits = maxdigits;

    /*
     * 双保险：EM_SETLIMITTEXT 是硬上限，subclass 给即时反馈
     */
    SendMessage(target, EM_SETLIMITTEXT,
                maxdigits > 0 ? (WPARAM)maxdigits : 0, 0);

    SetWindowSubclass(target, digit_edit_subclass, 2, (DWORD_PTR)maxdigits);
}

/* The `listbox' functions can also apply to combo boxes. */
void dlg_listbox_clear(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)));
    msg = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
           LB_RESETCONTENT : CB_RESETCONTENT);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, 0, 0);
}

void dlg_listbox_del(dlgcontrol *ctrl, dlgparam *dp, int index)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)));
    msg = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
           LB_DELETESTRING : CB_DELETESTRING);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, index, 0);
}

void dlg_listbox_add(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)));
    msg = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
           LB_ADDSTRING : CB_ADDSTRING);
    {
        wchar_t *wtext = cn_w(text);
        SendDlgItemMessageW(dp->hwnd, c->base_id+1, msg, 0, (LPARAM)wtext);
        sfree(wtext);
    }
}

/*
 * Each listbox entry may have a numeric id associated with it.
 * Note that some front ends only permit a string to be stored at
 * each position, which means that _if_ you put two identical
 * strings in any listbox then you MUST not assign them different
 * IDs and expect to get meaningful results back.
 */
void dlg_listbox_addwithid(dlgcontrol *ctrl, dlgparam *dp,
                           char const *text, int id)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg, msg2, index;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)));
    msg = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
           LB_ADDSTRING : CB_ADDSTRING);
    msg2 = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
            LB_SETITEMDATA : CB_SETITEMDATA);
    {
        wchar_t *wtext = cn_w(text);
        index = SendDlgItemMessageW(dp->hwnd, c->base_id+1, msg, 0,
                                    (LPARAM)wtext);
        sfree(wtext);
    }
    SendDlgItemMessageW(dp->hwnd, c->base_id+1, msg2, index, (LPARAM)id);
}

int dlg_listbox_getid(dlgcontrol *ctrl, dlgparam *dp, int index)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    /* cn: 同 dlg_listbox_index —— 控件不在当前面板时返回 -1。 */
    if (!c || c->ctrl->type != CTRL_LISTBOX)
        return -1;
    msg = (c->ctrl->listbox.height != 0 ? LB_GETITEMDATA : CB_GETITEMDATA);
    return
        SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, index, 0);
}

/* dlg_listbox_index returns <0 if no single element is selected. */
int dlg_listbox_index(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg, ret;
    /*
     * cn: 控件不在当前面板（winctrl 树里没有）时宽容返回 -1。
     * 非会话页上触发「连接」会走到历史列表回填分支，此时历史列表
     * 控件根本不存在 —— 原断言在这里必炸（主人实测踩中）。
     */
    if (!c || c->ctrl->type != CTRL_LISTBOX)
        return -1;
    if (c->ctrl->listbox.multisel) {
        assert(c->ctrl->listbox.height != 0); /* not combo box */
        ret = SendDlgItemMessage(dp->hwnd, c->base_id+1, LB_GETSELCOUNT, 0, 0);
        if (ret == LB_ERR || ret > 1)
            return -1;
    }
    msg = (c->ctrl->listbox.height != 0 ? LB_GETCURSEL : CB_GETCURSEL);
    ret = SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, 0, 0);
    if (ret == LB_ERR)
        return -1;
    else
        return ret;
}

bool dlg_listbox_issel(dlgcontrol *ctrl, dlgparam *dp, int index)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_LISTBOX &&
           c->ctrl->listbox.multisel &&
           c->ctrl->listbox.height != 0);
    return
        SendDlgItemMessage(dp->hwnd, c->base_id+1, LB_GETSEL, index, 0);
}

void dlg_listbox_select(dlgcontrol *ctrl, dlgparam *dp, int index)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)) &&
           !(c->ctrl->type == CTRL_LISTBOX && c->ctrl->listbox.multisel));
    msg = (c->ctrl->type == CTRL_LISTBOX && c->ctrl->listbox.height != 0 ?
           LB_SETCURSEL : CB_SETCURSEL);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, index, 0);

    if (c->ctrl->type == CTRL_LISTBOX && c->ctrl->listbox.height == 0) {
        /*
         * A dimmed list is painted from a picture of itself, and that
         * picture shows the text of whichever entry was selected when
         * it was taken, so a change of selection makes it stale.
         */
        HWND combo = GetDlgItem(dp->hwnd, c->base_id+1);
        if (combo && GetWindowLongPtr(combo, GWLP_USERDATA)) {
            combo_dim_invalidate(combo);
            InvalidateRect(combo, NULL, true);
        }
    }
}

/*
 * A drop-down list that can be asked to look inactive.
 *
 * The combo box paints its face itself and ignores the colours offered
 * through WM_CTLCOLOR*, so the muted appearance cannot be requested
 * through the normal colour messages. It does, however, have a native
 * disabled look, and that is what gets shown: while the list is marked
 * dim, its face is painted from a bitmap of itself taken while it was
 * temporarily disabled, which is the same picture the control would
 * have drawn on its own.
 *
 * The control is never actually left disabled - the disabled state is
 * only held for the instant needed to take the picture - so it stays
 * clickable and the dropped list keeps working normally.
 */
struct combo_dim {
    HWND combo;
    HBITMAP shot;               /* cached disabled appearance */
    int shotw, shoth;
    int shotsel;                /* selection index the picture shows */
    bool dim;                   /* draw the disabled picture */
    bool grabbing;              /* inside the snapshot, avoid recursion */
};

/*
 * Discard a cached picture, so that the next paint takes a fresh one.
 *
 * Needed whenever the control's contents change, since the picture
 * shows the text as it was when it was taken.
 */
static void combo_dim_invalidate(HWND combo)
{
    struct combo_dim *p = (struct combo_dim *)
        GetWindowLongPtr(combo, GWLP_USERDATA);

    if (p && p->shot) {
        DeleteObject(p->shot);
        p->shot = NULL;
        p->shotw = p->shoth = 0;
        p->shotsel = -1;
    }
}

/*
 * Take a picture of the control as it would look while disabled.
 *
 * The caller must already have disabled it. Returns false if a bitmap
 * could not be made, in which case the control simply keeps its normal
 * appearance.
 */
static bool combo_dim_snapshot(struct combo_dim *p)
{
    RECT r;
    HDC hdc, memdc;
    HBITMAP bmp, oldbmp;

    if (p->shot) {
        DeleteObject(p->shot);
        p->shot = NULL;
    }

    GetClientRect(p->combo, &r);
    if (r.right <= 0 || r.bottom <= 0)
        return false;

    hdc = GetDC(p->combo);
    if (!hdc)
        return false;
    memdc = CreateCompatibleDC(hdc);
    if (!memdc) {
        ReleaseDC(p->combo, hdc);
        return false;
    }
    bmp = CreateCompatibleBitmap(hdc, r.right, r.bottom);
    if (!bmp) {
        DeleteDC(memdc);
        ReleaseDC(p->combo, hdc);
        return false;
    }
    oldbmp = SelectObject(memdc, bmp);

    /*
     * Let the control paint itself into the bitmap. It is disabled at
     * this point, so this is exactly the picture wanted.
     */
    p->grabbing = true;
    SendMessage(p->combo, WM_PRINTCLIENT, (WPARAM)memdc,
                PRF_CLIENT | PRF_ERASEBKGND | PRF_NONCLIENT);
    p->grabbing = false;

    SelectObject(memdc, oldbmp);
    DeleteDC(memdc);
    ReleaseDC(p->combo, hdc);

    p->shot = bmp;
    p->shotw = r.right;
    p->shoth = r.bottom;
    p->shotsel = (int)SendMessage(p->combo, CB_GETCURSEL, 0, 0);
    return true;
}

/*
 * Paint the cached disabled picture over the control's face.
 *
 * Anything the control drew for itself has already happened by the
 * time this runs, so the picture is simply painted on top; the result
 * is the disabled appearance with no change to how the control behaves.
 */
static void combo_dim_paint(struct combo_dim *p, HDC hdc)
{
    HDC memdc;
    HGDIOBJ oldbmp;

    if (!p->shot)
        return;

    memdc = CreateCompatibleDC(hdc);
    if (!memdc)
        return;
    oldbmp = SelectObject(memdc, p->shot);
    BitBlt(hdc, 0, 0, p->shotw, p->shoth, memdc, 0, 0, SRCCOPY);
    SelectObject(memdc, oldbmp);
    DeleteDC(memdc);
}

static LRESULT CALLBACK combo_dim_subclass(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclass_id, DWORD_PTR ref_data)
{
    struct combo_dim *p = (struct combo_dim *)ref_data;

    switch (msg) {
      case WM_PAINT:
        if (p && p->dim && !p->grabbing) {
            PAINTSTRUCT ps;
            RECT r;
            BeginPaint(hwnd, &ps);

            /*
             * The picture has to match the control as it is now: if
             * the control has been resized, or its selection has
             * changed since the picture was taken, it is out of date.
             */
            GetClientRect(hwnd, &r);
            if (p->shot && (p->shotw != r.right || p->shoth != r.bottom ||
                            p->shotsel != (int)SendMessage(hwnd, CB_GETCURSEL,
                                                           0, 0))) {
                DeleteObject(p->shot);
                p->shot = NULL;
                p->shotsel = -1;
            }

            if (!p->shot) {
                /*
                 * No usable picture. The control has to be disabled for
                 * the duration of the snapshot, which must not happen
                 * while it is painting, so the paint is finished
                 * normally and the snapshot taken straight after.
                 */
                EndPaint(hwnd, &ps);
                LRESULT ret = DefSubclassProc(hwnd, msg, wParam, lParam);
                EnableWindow(hwnd, false);
                combo_dim_snapshot(p);
                EnableWindow(hwnd, true);
                InvalidateRect(hwnd, NULL, false);
                return ret;
            }

            /*
             * Paint normally first, then lay the disabled picture over
             * the result.
             */
            EndPaint(hwnd, &ps);
            {
                LRESULT ret = DefSubclassProc(hwnd, msg, wParam, lParam);
                HDC screen = GetDC(hwnd);
                if (screen) {
                    combo_dim_paint(p, screen);
                    ReleaseDC(hwnd, screen);
                }
                return ret;
            }
        }
        break;

      case WM_COMMAND:
        /*
         * A selection made in the dropped list changes the text on the
         * control's face, so any cached picture of it is out of date.
         */
        if (p && HIWORD(wParam) == CBN_SELCHANGE)
            combo_dim_invalidate(hwnd);
        break;

      case WM_NCDESTROY:
        if (p) {
            if (p->shot)
                DeleteObject(p->shot);
            SetWindowLongPtr(hwnd, GWLP_USERDATA, 0);
            sfree(p);
        }
        RemoveWindowSubclass(hwnd, combo_dim_subclass, 1);
        break;
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}


/*
 * Set whether a drop-down list is drawn in the muted colours.
 *
 * A combo box paints its own face and ignores the colours offered
 * through WM_CTLCOLOR*, so there is no way to ask it for a muted
 * appearance directly. What it does have is a native disabled look, so
 * that is what gets used: the control is subclassed (see
 * combo_dim_subclass above) and, while it is marked dim, the face it
 * paints is the disabled one, obtained from the control itself.
 */
void dlg_listbox_setdim(dlgcontrol *ctrl, dlgparam *dp, bool dim)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    struct combo_dim *p;
    HWND combo;

    if (!c || c->ctrl->type != CTRL_LISTBOX ||
        c->ctrl->listbox.height != 0 || c->ctrl->listbox.dimmed == dim)
        return;

    c->ctrl->listbox.dimmed = dim;

    combo = GetDlgItem(dp->hwnd, c->base_id+1);
    if (!combo)
        return;

    p = (struct combo_dim *)GetWindowLongPtr(combo, GWLP_USERDATA);
    if (!p) {
        p = snew(struct combo_dim);
        p->combo = combo;
        p->shot = NULL;
        p->shotw = p->shoth = 0;
        p->shotsel = -1;
        p->dim = false;
        p->grabbing = false;
        SetWindowLongPtr(combo, GWLP_USERDATA, (LONG_PTR)p);
        SetWindowSubclass(combo, combo_dim_subclass, 1, (DWORD_PTR)p);
    }

    p->dim = dim;
    if (!dim && p->shot) {
        DeleteObject(p->shot);
        p->shot = NULL;
        p->shotw = p->shoth = 0;
    }
    InvalidateRect(combo, NULL, true);
}

void dlg_text_set(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_TEXT);
    {
        wchar_t *wtext = cn_w(text);
        SetDlgItemTextW(dp->hwnd, c->base_id, wtext);
        sfree(wtext);
    }
}

void dlg_label_change(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    char *escaped = NULL;
    int id = -1;

    assert(c);
    switch (c->ctrl->type) {
      case CTRL_EDITBOX:
        escaped = shortcut_escape(text, c->ctrl->editbox.shortcut);
        id = c->base_id;
        break;
      case CTRL_RADIO:
        escaped = shortcut_escape(text, c->ctrl->radio.shortcut);
        id = c->base_id;
        break;
      case CTRL_CHECKBOX:
        escaped = shortcut_escape(text, ctrl->checkbox.shortcut);
        id = c->base_id;
        break;
      case CTRL_BUTTON:
        escaped = shortcut_escape(text, ctrl->button.shortcut);
        id = c->base_id;
        break;
      case CTRL_LISTBOX:
        escaped = shortcut_escape(text, ctrl->listbox.shortcut);
        id = c->base_id;
        break;
      case CTRL_FILESELECT:
        escaped = shortcut_escape(text, ctrl->fileselect.shortcut);
        if (ctrl->fileselect.just_button)
            id = c->base_id + 2;       /* the button */
        else
            id = c->base_id;           /* the label */
        break;
      case CTRL_FONTSELECT:
        escaped = shortcut_escape(text, ctrl->fontselect.shortcut);
        id = c->base_id;
        break;
      default:
        unreachable("bad control type in label_change");
    }
    if (escaped) {
        wchar_t *wescaped = cn_w(escaped);
        SetDlgItemTextW(dp->hwnd, id, wescaped);
        sfree(wescaped);
        sfree(escaped);
    }
}

void dlg_filesel_set(dlgcontrol *ctrl, dlgparam *dp, Filename *fn)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c);
    assert(c->ctrl->type == CTRL_FILESELECT);
    assert(!c->ctrl->fileselect.just_button);
    SetDlgItemTextW(dp->hwnd, c->base_id+1, fn->wpath);
}

Filename *dlg_filesel_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c);
    assert(c->ctrl->type == CTRL_FILESELECT);
    if (!c->ctrl->fileselect.just_button) {
        wchar_t *tmp = GetDlgItemTextW_alloc(dp->hwnd, c->base_id+1);
        Filename *ret = filename_from_wstr(tmp);
        sfree(tmp);
        return ret;
    } else {
        return filename_copy(c->data);
    }
}

void dlg_fontsel_set(dlgcontrol *ctrl, dlgparam *dp, FontSpec *fs)
{
    char *buf, *boldstr;
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_FONTSELECT);

    fontspec_free((FontSpec *)c->data);
    c->data = fontspec_copy(fs);

    boldstr = (fs->isbold ? "粗体, " : "");
    if (fs->height == 0)
        buf = dupprintf("字体: %s, %s默认高度", fs->name, boldstr);
    else
        buf = dupprintf("字体: %s, %s%d %s", fs->name, boldstr,
                        (fs->height < 0 ? -fs->height : fs->height),
                        (fs->height < 0 ? "像素" : "点"));
    {
        wchar_t *wbuf = cn_w(buf);
        SetDlgItemTextW(dp->hwnd, c->base_id+1, wbuf);
        sfree(wbuf);
    }
    sfree(buf);

    /*
     * cn: re-sync the fixed-pitch restriction from the stored setting.
     * This is now a read, not an inference from the chosen font: the
     * checkbox is authoritative. Inferring here would silently undo an
     * explicit "仅限等宽字体" choice the moment the user
     * picked a variable-pitch face.
     */
    dlg_auto_set_fixed_pitch_flag(dp);
}

FontSpec *dlg_fontsel_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_FONTSELECT);
    return fontspec_copy((FontSpec *)c->data);
}

/*
 * Bracketing a large set of updates in these two functions will
 * cause the front end (if possible) to delay updating the screen
 * until it's all complete, thus avoiding flicker.
 */
void dlg_update_start(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    if (c && c->ctrl->type == CTRL_LISTBOX) {
        SendDlgItemMessage(dp->hwnd, c->base_id+1, WM_SETREDRAW, false, 0);
    }
}

void dlg_update_done(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    if (c && c->ctrl->type == CTRL_LISTBOX) {
        HWND hw = GetDlgItem(dp->hwnd, c->base_id+1);
        SendMessage(hw, WM_SETREDRAW, true, 0);
        InvalidateRect(hw, NULL, true);
    }
}

void dlg_set_focus(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int id;
    HWND ctl;
    if (!c)
        return;
    switch (ctrl->type) {
      case CTRL_EDITBOX: id = c->base_id + 1; break;
      case CTRL_RADIO:
        for (id = c->base_id + ctrl->radio.nbuttons; id > 1; id--)
            if (IsDlgButtonChecked(dp->hwnd, id))
                break;
        /*
         * In the theoretically-unlikely case that no button was
         * selected, id should come out of this as 1, which is a
         * reasonable enough choice.
         */
        break;
      case CTRL_CHECKBOX: id = c->base_id; break;
      case CTRL_BUTTON: id = c->base_id; break;
      case CTRL_LISTBOX: id = c->base_id + 1; break;
      case CTRL_FILESELECT: id = c->base_id + 1; break;
      case CTRL_FONTSELECT: id = c->base_id + 2; break;
      default: id = c->base_id; break;
    }
    ctl = GetDlgItem(dp->hwnd, id);
    SetFocus(ctl);
}

/*
 * During event processing, you might well want to give an error
 * indication to the user. dlg_beep() is a quick and easy generic
 * error; dlg_error() puts up a message-box or equivalent.
 */
void dlg_beep(dlgparam *dp)
{
    MessageBeep(0);
}

void dlg_error_msg(dlgparam *dp, const char *msg)
{
    wchar_t *wmsg = cn_w(msg);
    wchar_t *wtitle = dp->errtitle ? cn_w(dp->errtitle) : NULL;
    MessageBoxW(dp->hwnd, wmsg, wtitle, MB_OK | MB_ICONERROR);
    sfree(wmsg);
    sfree(wtitle);
}

void dlg_info_msg(dlgparam *dp, const char *msg)
{
    wchar_t *wmsg = cn_w(msg);
    wchar_t *wtitle = cn_w("PuTTY");
    MessageBoxW(dp->hwnd, wmsg, wtitle, MB_OK | MB_ICONINFORMATION);
    sfree(wmsg);
    sfree(wtitle);
}

/*
 * This function signals to the front end that the dialog's
 * processing is completed, and passes an integer value (typically
 * a success status).
 */
void dlg_end(dlgparam *dp, int value)
{
    dp->ended = true;
    dp->endresult = value;
}

void dlg_refresh(dlgcontrol *ctrl, dlgparam *dp)
{
    int i, j;
    struct winctrl *c;
    bool track_changes = dp->track_changes;

    /*
     * Refreshing a control writes its value from the settings, which
     * can make an edit box emit EN_CHANGE. That is not a user edit, so
     * don't let it create a new undo step or dirty the dialog.
     */
    dp->track_changes = false;

    if (!ctrl) {
        /*
         * Send EVENT_REFRESH to absolutely everything.
         */
        for (j = 0; j < dp->nctrltrees; j++) {
            for (i = 0;
                 (c = winctrl_findbyindex(dp->controltrees[j], i)) != NULL;
                 i++) {
                if (c->ctrl && c->ctrl->handler != NULL)
                    c->ctrl->handler(c->ctrl, dp,
                                     dp->data, EVENT_REFRESH);
            }
        }
    } else {
        /*
         * Send EVENT_REFRESH to a specific control.
         */
        if (ctrl->handler != NULL)
            ctrl->handler(ctrl, dp, dp->data, EVENT_REFRESH);
    }

    dp->track_changes = track_changes;
}

void dlg_coloursel_start(dlgcontrol *ctrl, dlgparam *dp, int r, int g, int b)
{
    dp->coloursel_wanted = true;
    dp->coloursel_result.r = r;
    dp->coloursel_result.g = g;
    dp->coloursel_result.b = b;
}

bool dlg_coloursel_results(dlgcontrol *ctrl, dlgparam *dp,
                           int *r, int *g, int *b)
{
    if (dp->coloursel_result.ok) {
        *r = dp->coloursel_result.r;
        *g = dp->coloursel_result.g;
        *b = dp->coloursel_result.b;
        return true;
    } else
        return false;
}

void dlg_auto_set_fixed_pitch_flag(dlgparam *dp)
{
    Conf *conf = (Conf *)dp->data;

    /*
     * cn: The setting is now explicit (CONF_font_varpitch), so the
     * font selector's fixed-pitch restriction simply follows it.
     *
     * This deliberately does NOT write back to conf. The caller takes
     * the pristine baseline snapshot before opening the box, so
     * mutating conf here would make the dialog look dirty the moment
     * it appears and light up the save button with no user action.
     *
     * Upstream inferred this flag from the current font every time
     * the box opened, which is why the checkbox could never remember
     * anything. Reading the stored setting instead is the whole point
     * of the promotion to a real config option; the default (false =
     * restrict the font list to fixed-pitch faces) matches what the
     * old inference produced for the overwhelmingly common case of a
     * fixed-pitch terminal font.
     *
     * We assume here that any client of the dlg_* mechanism which is
     * using font selectors at all is also using a normal 'Conf *'
     * as dp->data.
     */
    dp->fixed_pitch_fonts = !conf_get_bool(conf, CONF_font_varpitch);
}

bool dlg_get_fixed_pitch_flag(dlgparam *dp)
{
    return dp->fixed_pitch_fonts;
}

void dlg_set_fixed_pitch_flag(dlgparam *dp, bool flag)
{
    dp->fixed_pitch_fonts = flag;
}

void dp_init(struct dlgparam *dp)
{
    dp->nctrltrees = 0;
    dp->data = NULL;
    dp->ended = false;
    dp->focused = dp->lastfocused = NULL;
    memset(dp->shortcuts, 0, sizeof(dp->shortcuts));
    dp->hwnd = NULL;
    dp->wintitle = dp->errtitle = NULL;
    dp->fixed_pitch_fonts = true;
    dp->apply_cb = NULL;
    dp->apply_ctx = NULL;
    dp->ctrlbox = NULL;
    dp->track_changes = false;
    dp->dirty = false;
    dp->last_change_ctrl = NULL;
    dp->undo_stack = NULL;
    dp->nundo = dp->undosize = 0;
}

void dp_add_tree(struct dlgparam *dp, struct winctrls *wc)
{
    assert(dp->nctrltrees < lenof(dp->controltrees));
    dp->controltrees[dp->nctrltrees++] = wc;
}

void dp_cleanup(struct dlgparam *dp)
{
    for (int i = 0; i < dp->nundo; i++)
        conf_free(dp->undo_stack[i]);
    sfree(dp->undo_stack);
    sfree(dp->wintitle);
    sfree(dp->errtitle);
}
