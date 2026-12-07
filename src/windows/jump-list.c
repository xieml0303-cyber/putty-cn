/*
 * jump-list.c: support for Windows 7 jump lists.
 *
 * The Windows 7 jumplist is a customizable list defined by the
 * application. It is persistent across application restarts: the OS
 * maintains the list when the app is not running. The list is shown
 * when the user right-clicks on the taskbar button of a running app
 * or a pinned non-running application. We use the jumplist to
 * maintain a list of recently started saved sessions, started either
 * by doubleclicking on a saved session, or with the command line
 * "-load" parameter.
 *
 * Since the jumplist is write-only: it can only be replaced and the
 * current list cannot be read, we must maintain the contents of the
 * list persistently in the registry. The file winstore.h contains
 * functions to directly manipulate these registry entries. This file
 * contains higher level functions to manipulate the jumplist.
 */

#include <assert.h>

#include "putty.h"
#include "storage.h"

#define MAX_JUMPLIST_ITEMS 30 /* PuTTY will never show more items in
                               * the jumplist than this, regardless of
                               * user preferences. */

/*
 * COM structures and functions.
 */
#ifndef PROPERTYKEY_DEFINED
#define PROPERTYKEY_DEFINED
typedef struct _tagpropertykey {
    GUID fmtid;
    DWORD pid;
} PROPERTYKEY;
#endif
#ifndef _REFPROPVARIANT_DEFINED
#define _REFPROPVARIANT_DEFINED
typedef PROPVARIANT *REFPROPVARIANT;
#endif
/* MinGW doesn't define this yet: */
#if !defined _PROPVARIANTINIT_DEFINED_ && !defined _PROPVARIANT_INIT_DEFINED_
#define _PROPVARIANTINIT_DEFINED_
#define PropVariantInit(pvar) memset((pvar),0,sizeof(PROPVARIANT))
#endif

#define IID_IShellLink IID_IShellLinkA

typedef struct ICustomDestinationListVtbl {
    HRESULT ( __stdcall *QueryInterface ) (
        /* [in] ICustomDestinationList*/ void *This,
        /* [in] */  const GUID * const riid,
        /* [out] */ void **ppvObject);

    ULONG ( __stdcall *AddRef )(
        /* [in] ICustomDestinationList*/ void *This);

    ULONG ( __stdcall *Release )(
        /* [in] ICustomDestinationList*/ void *This);

    HRESULT ( __stdcall *SetAppID )(
        /* [in] ICustomDestinationList*/ void *This,
        /* [string][in] */ LPCWSTR pszAppID);

    HRESULT ( __stdcall *BeginList )(
        /* [in] ICustomDestinationList*/ void *This,
        /* [out] */ UINT *pcMinSlots,
        /* [in] */  const GUID * const riid,
        /* [out] */ void **ppv);

    HRESULT ( __stdcall *AppendCategory )(
        /* [in] ICustomDestinationList*/ void *This,
        /* [string][in] */ LPCWSTR pszCategory,
        /* [in] IObjectArray*/ void *poa);

    HRESULT ( __stdcall *AppendKnownCategory )(
        /* [in] ICustomDestinationList*/ void *This,
        /* [in] KNOWNDESTCATEGORY*/ int category);

    HRESULT ( __stdcall *AddUserTasks )(
        /* [in] ICustomDestinationList*/ void *This,
        /* [in] IObjectArray*/ void *poa);

    HRESULT ( __stdcall *CommitList )(
        /* [in] ICustomDestinationList*/ void *This);

    HRESULT ( __stdcall *GetRemovedDestinations )(
        /* [in] ICustomDestinationList*/ void *This,
        /* [in] */ const IID * const riid,
        /* [out] */ void **ppv);

    HRESULT ( __stdcall *DeleteList )(
        /* [in] ICustomDestinationList*/ void *This,
        /* [string][unique][in] */ LPCWSTR pszAppID);

    HRESULT ( __stdcall *AbortList )(
        /* [in] ICustomDestinationList*/ void *This);

} ICustomDestinationListVtbl;

typedef struct ICustomDestinationList
{
    ICustomDestinationListVtbl *lpVtbl;
} ICustomDestinationList;

typedef struct IObjectArrayVtbl
{
    HRESULT ( __stdcall *QueryInterface )(
        /* [in] IObjectArray*/ void *This,
        /* [in] */ const GUID * const riid,
        /* [out] */ void **ppvObject);

    ULONG ( __stdcall *AddRef )(
        /* [in] IObjectArray*/ void *This);

    ULONG ( __stdcall *Release )(
        /* [in] IObjectArray*/ void *This);

    HRESULT ( __stdcall *GetCount )(
        /* [in] IObjectArray*/ void *This,
        /* [out] */ UINT *pcObjects);

    HRESULT ( __stdcall *GetAt )(
        /* [in] IObjectArray*/ void *This,
        /* [in] */ UINT uiIndex,
        /* [in] */ const GUID * const riid,
        /* [out] */ void **ppv);

} IObjectArrayVtbl;

typedef struct IObjectArray
{
    IObjectArrayVtbl *lpVtbl;
} IObjectArray;

typedef struct IShellLinkVtbl
{
    HRESULT ( __stdcall *QueryInterface )(
        /* [in] IShellLink*/ void *This,
        /* [in] */ const GUID * const riid,
        /* [out] */ void **ppvObject);

    ULONG ( __stdcall *AddRef )(
        /* [in] IShellLink*/ void *This);

    ULONG ( __stdcall *Release )(
        /* [in] IShellLink*/ void *This);

    HRESULT ( __stdcall *GetPath )(
        /* [in] IShellLink*/ void *This,
        /* [string][out] */ LPSTR pszFile,
        /* [in] */ int cch,
        /* [unique][out][in] */ WIN32_FIND_DATAA *pfd,
        /* [in] */ DWORD fFlags);

    HRESULT ( __stdcall *GetIDList )(
        /* [in] IShellLink*/ void *This,
        /* [out] LPITEMIDLIST*/ void **ppidl);

    HRESULT ( __stdcall *SetIDList )(
        /* [in] IShellLink*/ void *This,
        /* [in] LPITEMIDLIST*/ void *pidl);

    HRESULT ( __stdcall *GetDescription )(
        /* [in] IShellLink*/ void *This,
        /* [string][out] */ LPSTR pszName,
        /* [in] */ int cch);

    HRESULT ( __stdcall *SetDescription )(
        /* [in] IShellLink*/ void *This,
        /* [string][in] */ LPCSTR pszName);

    HRESULT ( __stdcall *GetWorkingDirectory )(
        /* [in] IShellLink*/ void *This,
        /* [string][out] */ LPSTR pszDir,
        /* [in] */ int cch);

    HRESULT ( __stdcall *SetWorkingDirectory )(
        /* [in] IShellLink*/ void *This,
        /* [string][in] */ LPCSTR pszDir);

    HRESULT ( __stdcall *GetArguments )(
        /* [in] IShellLink*/ void *This,
        /* [string][out] */ LPSTR pszArgs,
        /* [in] */ int cch);

    HRESULT ( __stdcall *SetArguments )(
        /* [in] IShellLink*/ void *This,
        /* [string][in] */ LPCSTR pszArgs);

    HRESULT ( __stdcall *GetHotkey )(
        /* [in] IShellLink*/ void *This,
        /* [out] */ WORD *pwHotkey);

    HRESULT ( __stdcall *SetHotkey )(
        /* [in] IShellLink*/ void *This,
        /* [in] */ WORD wHotkey);

    HRESULT ( __stdcall *GetShowCmd )(
        /* [in] IShellLink*/ void *This,
        /* [out] */ int *piShowCmd);

    HRESULT ( __stdcall *SetShowCmd )(
        /* [in] IShellLink*/ void *This,
        /* [in] */ int iShowCmd);

    HRESULT ( __stdcall *GetIconLocation )(
        /* [in] IShellLink*/ void *This,
        /* [string][out] */ LPSTR pszIconPath,
        /* [in] */ int cch,
        /* [out] */ int *piIcon);

    HRESULT ( __stdcall *SetIconLocation )(
        /* [in] IShellLink*/ void *This,
        /* [string][in] */ LPCSTR pszIconPath,
        /* [in] */ int iIcon);

    HRESULT ( __stdcall *SetRelativePath )(
        /* [in] IShellLink*/ void *This,
        /* [string][in] */ LPCSTR pszPathRel,
        /* [in] */ DWORD dwReserved);

    HRESULT ( __stdcall *Resolve )(
        /* [in] IShellLink*/ void *This,
        /* [unique][in] */ HWND hwnd,
        /* [in] */ DWORD fFlags);

    HRESULT ( __stdcall *SetPath )(
        /* [in] IShellLink*/ void *This,
        /* [string][in] */ LPCSTR pszFile);

} IShellLinkVtbl;

typedef struct IShellLink
{
    IShellLinkVtbl *lpVtbl;
} IShellLink;

typedef struct IObjectCollectionVtbl
{
    HRESULT ( __stdcall *QueryInterface )(
        /* [in] IShellLink*/ void *This,
        /* [in] */ const GUID * const riid,
        /* [out] */ void **ppvObject);

    ULONG ( __stdcall *AddRef )(
        /* [in] IShellLink*/ void *This);

    ULONG ( __stdcall *Release )(
        /* [in] IShellLink*/ void *This);

    HRESULT ( __stdcall *GetCount )(
        /* [in] IShellLink*/ void *This,
        /* [out] */ UINT *pcObjects);

    HRESULT ( __stdcall *GetAt )(
        /* [in] IShellLink*/ void *This,
        /* [in] */ UINT uiIndex,
        /* [in] */ const GUID * const riid,
        /* [iid_is][out] */ void **ppv);

    HRESULT ( __stdcall *AddObject )(
        /* [in] IShellLink*/ void *This,
        /* [in] */ void *punk);

    HRESULT ( __stdcall *AddFromArray )(
        /* [in] IShellLink*/ void *This,
        /* [in] */ IObjectArray *poaSource);

    HRESULT ( __stdcall *RemoveObjectAt )(
        /* [in] IShellLink*/ void *This,
        /* [in] */ UINT uiIndex);

    HRESULT ( __stdcall *Clear )(
        /* [in] IShellLink*/ void *This);

} IObjectCollectionVtbl;

typedef struct IObjectCollection
{
    IObjectCollectionVtbl *lpVtbl;
} IObjectCollection;

typedef struct IPropertyStoreVtbl
{
    HRESULT ( __stdcall *QueryInterface )(
        /* [in] IPropertyStore*/ void *This,
        /* [in] */ const GUID * const riid,
        /* [iid_is][out] */ void **ppvObject);

    ULONG ( __stdcall *AddRef )(
        /* [in] IPropertyStore*/ void *This);

    ULONG ( __stdcall *Release )(
        /* [in] IPropertyStore*/ void *This);

    HRESULT ( __stdcall *GetCount )(
        /* [in] IPropertyStore*/ void *This,
        /* [out] */ DWORD *cProps);

    HRESULT ( __stdcall *GetAt )(
        /* [in] IPropertyStore*/ void *This,
        /* [in] */ DWORD iProp,
        /* [out] */ PROPERTYKEY *pkey);

    HRESULT ( __stdcall *GetValue )(
        /* [in] IPropertyStore*/ void *This,
        /* [in] */ const PROPERTYKEY * const key,
        /* [out] */ PROPVARIANT *pv);

    HRESULT ( __stdcall *SetValue )(
        /* [in] IPropertyStore*/ void *This,
        /* [in] */ const PROPERTYKEY * const key,
        /* [in] */ REFPROPVARIANT propvar);

    HRESULT ( __stdcall *Commit )(
        /* [in] IPropertyStore*/ void *This);
} IPropertyStoreVtbl;

typedef struct IPropertyStore
{
    IPropertyStoreVtbl *lpVtbl;
} IPropertyStore;

static const CLSID CLSID_DestinationList = {
    0x77f10cf0, 0x3db5, 0x4966, {0xb5,0x20,0xb7,0xc5,0x4f,0xd3,0x5e,0xd6}
};
static const CLSID CLSID_ShellLink = {
    0x00021401, 0x0000, 0x0000, {0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}
};
static const CLSID CLSID_EnumerableObjectCollection = {
    0x2d3468c1, 0x36a7, 0x43b6, {0xac,0x24,0xd3,0xf0,0x2f,0xd9,0x60,0x7a}
};
static const IID IID_IObjectCollection = {
    0x5632b1a4, 0xe38a, 0x400a, {0x92,0x8a,0xd4,0xcd,0x63,0x23,0x02,0x95}
};
static const IID IID_IShellLink = {
    0x000214ee, 0x0000, 0x0000, {0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}
};
static const IID IID_ICustomDestinationList = {
    0x6332debf, 0x87b5, 0x4670, {0x90,0xc0,0x5e,0x57,0xb4,0x08,0xa4,0x9e}
};
static const IID IID_IObjectArray = {
    0x92ca9dcd, 0x5622, 0x4bba, {0xa8,0x05,0x5e,0x9f,0x54,0x1b,0xd8,0xc9}
};
static const IID IID_IPropertyStore = {
    0x886d8eeb, 0x8cf2, 0x4446, {0x8d,0x02,0xcd,0xba,0x1d,0xbd,0xcf,0x99}
};
static const PROPERTYKEY PKEY_Title = {
    {0xf29f85e0, 0x4ff9, 0x1068, {0xab,0x91,0x08,0x00,0x2b,0x27,0xb3,0xd9}},
    0x00000002
};

/* Type-checking macro to provide arguments for CoCreateInstance()
 * etc, ensuring that 'obj' really is a 'type **'. */
#define typecheck(checkexpr, result) \
    (sizeof(checkexpr) ? (result) : (result))
#define COMPTR(type, obj) &IID_##type, \
    typecheck((obj)-(type **)(obj), (void **)(void *)(obj))

static char putty_path[2048];

/*
 * cn: 「最近会话」条目的显示名（2026-12-07 主人要求）。
 *
 * 原来直接拿保存会话名（如 cntest51）当标题，看不出连的是哪台机器。
 * 现在按会话配置显示连接目标：串口会话显示「串口」，网络会话显示
 * 「主机:端口」（如 192.0.2.10:10022，文档示例地址）；读不到配置
 * （默认设置、配置损坏）才退回会话名。调用方 sfree。
 */
static char *cn_jumplist_entry_title(const char *sessionname)
{
    settings_r *settings = open_settings_r(sessionname);
    char *protocol, *host, *title;
    int port;

    if (!settings)
        return dupstr(sessionname);

    protocol = read_setting_s(settings, "Protocol");
    host = read_setting_s(settings, "HostName");
    port = read_setting_i(settings, "PortNumber", 0);
    close_settings_r(settings);

    if (protocol && !strcmp(protocol, "serial")) {
        sfree(protocol);
        sfree(host);
        return dupstr("串口");
    }

    if (host && *host) {
        if (port <= 0) {
            /* 会话里没存端口时，按协议给常见默认值 */
            if (protocol && !strcmp(protocol, "telnet"))
                port = 23;
            else if (protocol && !strcmp(protocol, "rlogin"))
                port = 513;
            else
                port = 22;
        }
        title = dupprintf("%s:%d", host, port);
    } else {
        title = dupstr(sessionname);
    }

    sfree(protocol);
    sfree(host);
    return title;
}

/*
 * Function to make an IShellLink describing a particular PuTTY
 * command. If 'appname' is null, the command run will be the one
 * returned by GetModuleFileName, i.e. our own executable; if it's
 * non-null then it will be assumed to be a filename in the same
 * directory as our own executable, and the return value will be NULL
 * if that file doesn't exist.
 *
 * If 'sessionname' is null then no command line will be passed to the
 * program. If it's non-null, the command line will be that text
 * prefixed with an @ (to load a PuTTY saved session).
 *
 * Hence, you can launch a saved session using make_shell_link(NULL,
 * sessionname), and launch another app using e.g.
 * make_shell_link("puttygen.exe", NULL).
 */
static IShellLink *make_link(const char *appname,
                             const char *arguments,
                             const char *title,
                             const char *description)
{
    IShellLink *ret;
    char *app_path;
    IPropertyStore *pPS;
    PROPVARIANT pv;

    /* Retrieve path to executable. */
    if (!putty_path[0]) {
        wchar_t wpath[2048];
        char *tmp;
        GetModuleFileNameW(NULL, wpath, lenof(wpath) - 1);
        tmp = dup_wc_to_mb(CP_UTF8, wpath, "?");
        strncpy(putty_path, tmp, sizeof(putty_path) - 1);
        putty_path[sizeof(putty_path) - 1] = '\0';
        sfree(tmp);
    }
    if (appname) {
        char *p, *q = putty_path;

        if ((p = strrchr(q, '\\')) != NULL) q = p+1;
        if ((p = strrchr(q, ':')) != NULL) q = p+1;
        app_path = dupprintf("%.*s%s", (int)(q - putty_path), putty_path,
                             appname);
        {
            wchar_t *wapp = dup_mb_to_wc(CP_UTF8, app_path);
            bool exists = GetFileAttributesW(wapp) != INVALID_FILE_ATTRIBUTES;
            sfree(wapp);
            if (!exists) {
                sfree(app_path);
                return NULL;
            }
        }
    } else {
        app_path = dupstr(putty_path);
    }

    /* Create the new item. */
    if (!SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL,
                                    CLSCTX_INPROC_SERVER,
                                    COMPTR(IShellLink, &ret)))) {
        sfree(app_path);
        return NULL;
    }

    /* Set path, parameters, icon and description. */
    ret->lpVtbl->SetPath(ret, app_path);
    ret->lpVtbl->SetArguments(ret, arguments ? arguments : "");
    ret->lpVtbl->SetDescription(ret, description ? description : "");
    ret->lpVtbl->SetIconLocation(ret, app_path, 0);

    /* To set the link title, we require the property store of the link. */
    if (SUCCEEDED(ret->lpVtbl->QueryInterface(ret,
                                              COMPTR(IPropertyStore, &pPS)))) {
        /*
         * cn: 标题用宽字符写入，避免「串口」这类中文在 GBK 系统上乱码。
         */
        PropVariantInit(&pv);
        pv.vt = VT_LPWSTR;
        pv.pwszVal = dup_mb_to_wc(CP_UTF8, title ? title : "");
        pPS->lpVtbl->SetValue(pPS, &PKEY_Title, &pv);
        sfree(pv.pwszVal);
        pPS->lpVtbl->Commit(pPS);
        pPS->lpVtbl->Release(pPS);
    }

    sfree(app_path);

    return ret;
}

static IShellLink *make_shell_link(const char *appname,
                                   const char *sessionname)
{
    IShellLink *ret;
    char *param_string, *desc_string, *title;
    settings_r *psettings_tmp;

    /* Check if this is a valid session, otherwise don't add. */
    if (sessionname) {
        psettings_tmp = open_settings_r(sessionname);
        if (!psettings_tmp)
            return NULL;
        close_settings_r(psettings_tmp);

        /* The leading space is reported to work around a Windows 10
         * behaviour change in which an argument string starting with
         * '@' causes the SetArguments method to silently do the wrong
         * thing. */
        param_string = dupcat(" @", sessionname);
        desc_string = dupcat("连接到 PuTTY 会话 '", sessionname, "'");
        /*
         * cn: 标题按连接目标显示（串口 / 主机:端口），见
         * cn_jumplist_entry_title。
         */
        title = cn_jumplist_entry_title(sessionname);
    } else {
        assert(appname);
        param_string = dupstr("");
        desc_string = dupprintf("Run %.*s",
                                (int)strcspn(appname, "."), appname);
        title = dupstr(desc_string);
    }

    ret = make_link(appname, param_string, title, desc_string);

    sfree(param_string);
    sfree(desc_string);
    sfree(title);
    return ret;
}

/*
 * cn: 用最近连接历史生成跳转条目（2026-12-07 主人要求）。
 *
 * 配置窗口「已保存的会话」列的是最近连接过的目标（主机 + 端口），
 * 这里把它们映射进任务栏的「最近会话」：标题显示「主机:端口」，
 * 点开直接按该协议发起连接。串口历史不在这份列表里（见
 * config.c 的注释），串口条目由保存会话分支负责显示为「串口」。
 */
static IShellLink *make_recent_link(const struct recent_conn *rc)
{
    IShellLink *ret;
    char *args, *title, *desc;

    /*
     * cn: 只传目标地址，用户名 / 密码 / 协议由程序启动时从最近连接
     * 历史里取回（见 windows/putty.c 的 -cnrecent）。这样保存过的
     * 密码能自动应答登录提示，同时密码不会出现在命令行或跳转列表
     * 的缓存文件里（2026-12-07 主人反馈“只输账号不输密码”）。
     */
    if (rc->port > 0)
        args = dupprintf("-cnrecent %s|%d", rc->host, rc->port);
    else
        args = dupprintf("-cnrecent %s|0", rc->host);

    if (rc->port > 0)
        title = dupprintf("%s:%d", rc->host, rc->port);
    else
        title = dupstr(rc->host);

    desc = dupprintf("连接到 %s", title);

    ret = make_link(NULL, args, title, desc);

    sfree(args);
    sfree(title);
    sfree(desc);
    return ret;
}

/*
 * cn: 判断某条链接是否被用户从跳转列表里删掉了。
 *
 * Windows 通过 BeginList 把用户删除的条目放进 user-removed 列表；
 * 我们按链接描述（description）比对，命中就不再加回去。保存会话与
 * 最近连接两类条目都必须过这一关，否则删掉的条目每次启动都会复活。
 */
static bool cn_link_is_removed(IObjectArray *removed, UINT nremoved,
                               IShellLink *link)
{
    UINT i;
    char desc1[2048];

    if (!removed || nremoved == 0)
        return false;
    if (!SUCCEEDED(link->lpVtbl->GetDescription(link, desc1,
                                                sizeof(desc1) - 1)))
        return false;

    for (i = 0; i < nremoved; i++) {
        IShellLink *rlink;
        char desc2[2048];

        if (SUCCEEDED(removed->lpVtbl->GetAt(
                          removed, i, COMPTR(IShellLink, &rlink)))) {
            bool same =
                SUCCEEDED(rlink->lpVtbl->GetDescription(
                              rlink, desc2, sizeof(desc2) - 1)) &&
                !strcmp(desc1, desc2);
            rlink->lpVtbl->Release(rlink);
            if (same)
                return true;
        }
    }
    return false;
}

/* Updates jumplist from registry. */
static void update_jumplist_from_registry(void)
{
    const char *piterator;
    UINT num_items;
    int jumplist_counter;
    UINT nremoved;
    /*
     * cn: 已加入条目的标题，用于去重 —— 最近连接历史与保存会话可能
     * 指向同一台主机，标题一样时只保留前面的历史条目。
     */
    char *added[MAX_JUMPLIST_ITEMS];
    int nadded = 0;
    int ai;

    /* Variables used by the cleanup code must be initialised to NULL,
     * so that we don't try to free or release them if they were never
     * set up. */
    ICustomDestinationList *pCDL = NULL;
    char *pjumplist_reg_entries = NULL;
    IObjectCollection *collection = NULL;
    IObjectArray *array = NULL;
    IShellLink *link = NULL;
    IObjectArray *pRemoved = NULL;
    bool need_abort = false;

    /*
     * Create an ICustomDestinationList: the top-level object which
     * deals with jump list management.
     */
    if (!SUCCEEDED(CoCreateInstance(&CLSID_DestinationList, NULL,
                                    CLSCTX_INPROC_SERVER,
                                    COMPTR(ICustomDestinationList, &pCDL))))
        goto cleanup;

    /*
     * Call its BeginList method to start compiling a list. This gives
     * us back 'num_items' (a hint derived from systemwide
     * configuration about how many things to put on the list) and
     * 'pRemoved' (user configuration about things to leave off the
     * list).
     */
    if (!SUCCEEDED(pCDL->lpVtbl->BeginList(pCDL, &num_items,
                                           COMPTR(IObjectArray, &pRemoved))))
        goto cleanup;
    need_abort = true;
    if (!SUCCEEDED(pRemoved->lpVtbl->GetCount(pRemoved, &nremoved)))
        nremoved = 0;

    /*
     * Create an object collection to form the 'Recent Sessions'
     * category on the jump list.
     */
    if (!SUCCEEDED(CoCreateInstance(&CLSID_EnumerableObjectCollection,
                                    NULL, CLSCTX_INPROC_SERVER,
                                    COMPTR(IObjectCollection, &collection))))
        goto cleanup;

    /*
     * cn: 先把「最近连接历史」映射进「最近会话」（2026-12-07 主人要求）。
     *
     * 配置窗口「已保存的会话」列的就是这些目标（主机 + 端口），标题
     * 与那边保持一致，点开直接按该协议发起连接。串口历史不在其中，
     * 串口条目由下面的保存会话分支显示为「串口」。
     */
    jumplist_counter = 0;
    {
        int nconns = 0, ci;
        struct recent_conn *conns = get_recent_conns(&nconns);

        for (ci = 0;
             ci < nconns &&
             jumplist_counter < min(MAX_JUMPLIST_ITEMS, (int)num_items);
             ci++) {
            char *title;

            if (!conns[ci].host || !conns[ci].host[0])
                continue;
            link = make_recent_link(&conns[ci]);
            if (!link)
                continue;
            /* 用户删掉过的条目不再加回去，与保存会话分支一致。 */
            if (cn_link_is_removed(pRemoved, nremoved, link)) {
                link->lpVtbl->Release(link);
                link = NULL;
                continue;
            }

            title = conns[ci].port > 0
                ? dupprintf("%s:%d", conns[ci].host, conns[ci].port)
                : dupstr(conns[ci].host);
            collection->lpVtbl->AddObject(collection, link);
            link->lpVtbl->Release(link);
            link = NULL;
            jumplist_counter++;
            if (nadded < MAX_JUMPLIST_ITEMS)
                added[nadded++] = title;
            else
                sfree(title);
        }
        free_recent_conns(conns, nconns);
    }

    /*
     * Go through the jump list entries from the registry and add each
     * one to the collection.
     */
    pjumplist_reg_entries = get_jumplist_registry_entries();
    piterator = pjumplist_reg_entries;
    while (*piterator != '\0' &&
           (jumplist_counter < min(MAX_JUMPLIST_ITEMS, (int) num_items))) {
        char *title = cn_jumplist_entry_title(piterator);
        bool dup = false;

        /* cn: 与上面历史条目同目标时跳过，避免菜单出现两条一样的地址。 */
        for (ai = 0; ai < nadded; ai++)
            if (!strcmp(added[ai], title)) {
                dup = true;
                break;
            }
        if (dup) {
            sfree(title);
            piterator += strlen(piterator) + 1;
            continue;
        }

        link = make_shell_link(NULL, piterator);
        if (link) {
            /*
             * Check that the link isn't in the user-removed list.
             */
            bool found = cn_link_is_removed(pRemoved, nremoved, link);

            if (!found) {
                collection->lpVtbl->AddObject(collection, link);
                jumplist_counter++;
                if (nadded < MAX_JUMPLIST_ITEMS)
                    added[nadded++] = title;
                else
                    sfree(title);
            } else {
                sfree(title);
            }

            link->lpVtbl->Release(link);
            link = NULL;
        } else {
            sfree(title);
        }
        piterator += strlen(piterator) + 1;
    }
    sfree(pjumplist_reg_entries);
    pjumplist_reg_entries = NULL;
    for (ai = 0; ai < nadded; ai++)
        sfree(added[ai]);

    /*
     * Get the array form of the collection we've just constructed,
     * and put it in the jump list.
     */
    if (!SUCCEEDED(collection->lpVtbl->QueryInterface(
                       collection, COMPTR(IObjectArray, &array))))
        goto cleanup;

    pCDL->lpVtbl->AppendCategory(pCDL, L"最近会话", array);

    /*
     * Create an object collection to form the 'Tasks' category on the
     * jump list.
     */
    if (!SUCCEEDED(CoCreateInstance(&CLSID_EnumerableObjectCollection,
                                    NULL, CLSCTX_INPROC_SERVER,
                                    COMPTR(IObjectCollection, &collection))))
        goto cleanup;

    /*
     * Add task entries for PuTTYgen and Pageant.
     */
    piterator = "Pageant.exe\0PuTTYgen.exe\0\0";
    while (*piterator != '\0') {
        link = make_shell_link(piterator, NULL);
        if (link) {
            collection->lpVtbl->AddObject(collection, link);
            link->lpVtbl->Release(link);
            link = NULL;
        }
        piterator += strlen(piterator) + 1;
    }

    /*
     * Get the array form of the collection we've just constructed,
     * and put it in the jump list.
     */
    if (!SUCCEEDED(collection->lpVtbl->QueryInterface(
                       collection, COMPTR(IObjectArray, &array))))
        goto cleanup;

    pCDL->lpVtbl->AddUserTasks(pCDL, array);

    /*
     * Now we can clean up the array and collection variables, so as
     * to be able to reuse them.
     */
    array->lpVtbl->Release(array);
    array = NULL;
    collection->lpVtbl->Release(collection);
    collection = NULL;

    /*
     * Create another object collection to form the user tasks
     * category.
     */
    if (!SUCCEEDED(CoCreateInstance(&CLSID_EnumerableObjectCollection,
                                    NULL, CLSCTX_INPROC_SERVER,
                                    COMPTR(IObjectCollection, &collection))))
        goto cleanup;

    /*
     * Get the array form of the collection we've just constructed,
     * and put it in the jump list.
     */
    if (!SUCCEEDED(collection->lpVtbl->QueryInterface(
                       collection, COMPTR(IObjectArray, &array))))
        goto cleanup;

    pCDL->lpVtbl->AddUserTasks(pCDL, array);

    /*
     * Now we can clean up the array and collection variables, so as
     * to be able to reuse them.
     */
    array->lpVtbl->Release(array);
    array = NULL;
    collection->lpVtbl->Release(collection);
    collection = NULL;

    /*
     * Commit the jump list.
     */
    pCDL->lpVtbl->CommitList(pCDL);
    need_abort = false;

    /*
     * Clean up.
     */
  cleanup:
    if (pRemoved) pRemoved->lpVtbl->Release(pRemoved);
    if (pCDL && need_abort) pCDL->lpVtbl->AbortList(pCDL);
    if (pCDL) pCDL->lpVtbl->Release(pCDL);
    if (collection) collection->lpVtbl->Release(collection);
    if (array) array->lpVtbl->Release(array);
    if (link) link->lpVtbl->Release(link);
    sfree(pjumplist_reg_entries);
}

/* Clears the entire jumplist. */
void clear_jumplist(void)
{
    ICustomDestinationList *pCDL;

    if (CoCreateInstance(&CLSID_DestinationList, NULL, CLSCTX_INPROC_SERVER,
                         COMPTR(ICustomDestinationList, &pCDL)) == S_OK) {
        pCDL->lpVtbl->DeleteList(pCDL, NULL);
        pCDL->lpVtbl->Release(pCDL);
    }

}

/*
 * cn: 按当前注册表条目重建「最近会话」跳转列表（2026-12-07）。
 *
 * 条目标题现在取自会话配置（串口 / 主机:端口），配置改了、或者换了
 * 机器，旧标题就过时了。程序启动时重建一次，保证右键菜单与保存的
 * 会话一致；用户手动从列表中删掉的条目由 BeginList 的 pRemoved 过滤，
 * 不会复活。
 */
void refresh_jumplist(void)
{
    update_jumplist_from_registry();
}

/* Adds a saved session to the Windows 7 jumplist. */
void add_session_to_jumplist(const char * const sessionname)
{
    if ((osMajorVersion < 6) || (osMajorVersion == 6 && osMinorVersion < 1))
        return;                        /* do nothing on pre-Win7 systems */

    if (add_to_jumplist_registry(sessionname) == JUMPLISTREG_OK) {
        update_jumplist_from_registry();
    } else {
        /* Make sure we don't leave the jumplist dangling. */
        clear_jumplist();
    }
}

/* Removes a saved session from the Windows jumplist. */
void remove_session_from_jumplist(const char * const sessionname)
{
    if ((osMajorVersion < 6) || (osMajorVersion == 6 && osMinorVersion < 1))
        return;                        /* do nothing on pre-Win7 systems */

    if (remove_from_jumplist_registry(sessionname) == JUMPLISTREG_OK) {
        update_jumplist_from_registry();
    } else {
        /* Make sure we don't leave the jumplist dangling. */
        clear_jumplist();
    }
}

/* Set Explicit App User Model Id to fix removable media error with
   jump lists */

bool set_explicit_app_user_model_id(void)
{
    DECL_WINDOWS_FUNCTION(
        static, HRESULT, SetCurrentProcessExplicitAppUserModelID, (PCWSTR));

    static HMODULE shell32_module = 0;

    if (!shell32_module) {
        shell32_module = load_system32_dll("Shell32.dll");
        /*
         * We can't typecheck this function here, because it's defined
         * in <shobjidl.h>, which we're not including due to clashes
         * with all the manual-COM machinery above.
         */
        GET_WINDOWS_FUNCTION_NO_TYPECHECK(
            shell32_module, SetCurrentProcessExplicitAppUserModelID);
    }

    if (p_SetCurrentProcessExplicitAppUserModelID) {
        const wchar_t *id = get_app_user_model_id();
        if (p_SetCurrentProcessExplicitAppUserModelID(id) == S_OK) {
            return true;
        }
        return false;
    }
    /* Function doesn't exist, which is ok for Pre-7 systems */

    return true;

}
