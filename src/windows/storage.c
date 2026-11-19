/*
 * storage.c: Windows-specific implementation of the interface
 * defined in storage.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <assert.h>
#include "putty.h"
#include "storage.h"

#include <shlobj.h>
#include <wincrypt.h>
#ifndef CSIDL_APPDATA
#define CSIDL_APPDATA 0x001a
#endif
#ifndef CSIDL_LOCAL_APPDATA
#define CSIDL_LOCAL_APPDATA 0x001c
#endif

static const char *const reg_jumplist_key = PUTTY_REG_POS "\\Jumplist";
static const char *const reg_jumplist_value = "最近的会话";
static const char *const puttystr = PUTTY_REG_POS "\\Sessions";
static const char *const host_ca_key = PUTTY_REG_POS "\\SshHostCAs";

static bool tried_shgetfolderpath = false;
static HMODULE shell32_module = NULL;
DECL_WINDOWS_FUNCTION(static, HRESULT, SHGetFolderPathW,
                      (HWND, int, HANDLE, DWORD, LPWSTR));

struct settings_w {
    HKEY sesskey;
};

settings_w *open_settings_w(const char *sessionname, char **errmsg)
{
    *errmsg = NULL;

    if (!sessionname || !*sessionname)
        sessionname = "默认设置";

    strbuf *sb = strbuf_new();
    escape_registry_key(sessionname, sb);

    HKEY sesskey = create_regkey(HKEY_CURRENT_USER, puttystr, sb->s);
    if (!sesskey) {
        *errmsg = dupprintf("无法创建注册表主键\n"
                            "HKEY_CURRENT_USER\\%s\\%s", puttystr, sb->s);
        strbuf_free(sb);
        return NULL;
    }
    strbuf_free(sb);

    settings_w *handle = snew(settings_w);
    handle->sesskey = sesskey;
    return handle;
}

void write_setting_s(settings_w *handle, const char *key, const char *value)
{
    if (handle)
        put_reg_sz(handle->sesskey, key, value);
}

void write_setting_i(settings_w *handle, const char *key, int value)
{
    if (handle)
        put_reg_dword(handle->sesskey, key, value);
}

void close_settings_w(settings_w *handle)
{
    close_regkey(handle->sesskey);
    sfree(handle);
}

struct settings_r {
    HKEY sesskey;
};

settings_r *open_settings_r(const char *sessionname)
{
    if (!sessionname || !*sessionname)
        sessionname = "默认设置";

    strbuf *sb = strbuf_new();
    escape_registry_key(sessionname, sb);
    HKEY sesskey = open_regkey_ro(HKEY_CURRENT_USER, puttystr, sb->s);
    strbuf_free(sb);

    if (!sesskey)
        return NULL;

    settings_r *handle = snew(settings_r);
    handle->sesskey = sesskey;
    return handle;
}

char *read_setting_s(settings_r *handle, const char *key)
{
    if (!handle)
        return NULL;
    return get_reg_sz(handle->sesskey, key);
}

int read_setting_i(settings_r *handle, const char *key, int defvalue)
{
    DWORD val;
    if (!handle || !get_reg_dword(handle->sesskey, key, &val))
        return defvalue;
    else
        return val;
}

FontSpec *read_setting_fontspec(settings_r *handle, const char *name)
{
    char *settingname;
    char *fontname;
    FontSpec *ret;
    int isbold, height, charset;

    fontname = read_setting_s(handle, name);
    if (!fontname)
        return NULL;

    settingname = dupcat(name, "IsBold");
    isbold = read_setting_i(handle, settingname, -1);
    sfree(settingname);
    if (isbold == -1) {
        sfree(fontname);
        return NULL;
    }

    settingname = dupcat(name, "CharSet");
    charset = read_setting_i(handle, settingname, -1);
    sfree(settingname);
    if (charset == -1) {
        sfree(fontname);
        return NULL;
    }

    settingname = dupcat(name, "Height");
    height = read_setting_i(handle, settingname, INT_MIN);
    sfree(settingname);
    if (height == INT_MIN) {
        sfree(fontname);
        return NULL;
    }

    ret = fontspec_new(fontname, isbold, height, charset);
    sfree(fontname);
    return ret;
}

void write_setting_fontspec(settings_w *handle,
                            const char *name, FontSpec *font)
{
    char *settingname;

    write_setting_s(handle, name, font->name);
    settingname = dupcat(name, "IsBold");
    write_setting_i(handle, settingname, font->isbold);
    sfree(settingname);
    settingname = dupcat(name, "CharSet");
    write_setting_i(handle, settingname, font->charset);
    sfree(settingname);
    settingname = dupcat(name, "Height");
    write_setting_i(handle, settingname, font->height);
    sfree(settingname);
}

Filename *read_setting_filename(settings_r *handle, const char *name)
{
    char *tmp = read_setting_s(handle, name);
    if (tmp) {
        Filename *ret = filename_from_str(tmp);
        sfree(tmp);
        return ret;
    } else
        return NULL;
}

void write_setting_filename(settings_w *handle,
                            const char *name, Filename *result)
{
    /*
     * When saving a session involving a Filename, we use the 'cpath'
     * member of the Filename structure, because otherwise we break
     * backwards compatibility with existing saved sessions.
     *
     * This means that 'exotic' filenames - those including Unicode
     * characters outside the host system's CP_ACP default code page -
     * cannot be represented faithfully, and saving and reloading a
     * Conf including one will break it.
     *
     * This can't be fixed without breaking backwards compatibility,
     * and if we're going to break compatibility then we should break
     * it good and hard (the Nanny Ogg principle), and devise a
     * completely fresh storage representation that fixes as many
     * other legacy problems as possible at the same time.
     */
    write_setting_s(handle, name, result->cpath); /* FIXME */
}

void close_settings_r(settings_r *handle)
{
    if (handle) {
        close_regkey(handle->sesskey);
        sfree(handle);
    }
}

void del_settings(const char *sessionname)
{
    HKEY rkey = open_regkey_rw(HKEY_CURRENT_USER, puttystr);
    if (!rkey)
        return;

    strbuf *sb = strbuf_new();
    escape_registry_key(sessionname, sb);
    del_regkey(rkey, sb->s);
    strbuf_free(sb);

    close_regkey(rkey);

    remove_session_from_jumplist(sessionname);
}

struct settings_e {
    HKEY key;
    int i;
};

settings_e *enum_settings_start(void)
{
    HKEY key = open_regkey_ro(HKEY_CURRENT_USER, puttystr);
    if (!key)
        return NULL;

    settings_e *e = snew(settings_e);
    if (e) {
        e->key = key;
        e->i = 0;
    }

    return e;
}

bool enum_settings_next(settings_e *e, strbuf *sb)
{
    char *name = enum_regkey(e->key, e->i);
    if (!name)
        return false;

    unescape_registry_key(name, sb);
    sfree(name);
    e->i++;
    return true;
}

void enum_settings_finish(settings_e *e)
{
    close_regkey(e->key);
    sfree(e);
}

static void hostkey_regname(strbuf *sb, const char *hostname,
                            int port, const char *keytype)
{
    put_fmt(sb, "%s@%d:", keytype, port);
    escape_registry_key(hostname, sb);
}

int check_stored_host_key(const char *hostname, int port,
                          const char *keytype, const char *key)
{
    /*
     * Read a saved key in from the registry and see what it says.
     */
    strbuf *regname = strbuf_new();
    hostkey_regname(regname, hostname, port, keytype);

    HKEY rkey = open_regkey_ro(HKEY_CURRENT_USER,
                               PUTTY_REG_POS "\\SshHostKeys");
    if (!rkey) {
        strbuf_free(regname);
        return 1;                      /* key does not exist in registry */
    }

    char *otherstr = get_reg_sz(rkey, regname->s);
    if (!otherstr && !strcmp(keytype, "rsa")) {
        /*
         * Key didn't exist. If the key type is RSA, we'll try
         * another trick, which is to look up the _old_ key format
         * under just the hostname and translate that.
         */
        char *justhost = regname->s + 1 + strcspn(regname->s, ":");
        char *oldstyle = get_reg_sz(rkey, justhost);

        if (oldstyle) {
            /*
             * The old format is two old-style bignums separated by
             * a slash. An old-style bignum is made of groups of
             * four hex digits: digits are ordered in sensible
             * (most to least significant) order within each group,
             * but groups are ordered in silly (least to most)
             * order within the bignum. The new format is two
             * ordinary C-format hex numbers (0xABCDEFG...XYZ, with
             * A nonzero except in the special case 0x0, which
             * doesn't appear anyway in RSA keys) separated by a
             * comma. All hex digits are lowercase in both formats.
             */
            strbuf *new = strbuf_new();
            const char *q = oldstyle;
            int i, j;

            for (i = 0; i < 2; i++) {
                int ndigits, nwords;
                put_datapl(new, PTRLEN_LITERAL("0x"));
                ndigits = strcspn(q, "/");      /* find / or end of string */
                nwords = ndigits / 4;
                /* now trim ndigits to remove leading zeros */
                while (q[(ndigits - 1) ^ 3] == '0' && ndigits > 1)
                    ndigits--;
                /* now move digits over to new string */
                for (j = ndigits; j-- > 0 ;)
                    put_byte(new, q[j ^ 3]);
                q += nwords * 4;
                if (*q) {
                    q++;                 /* eat the slash */
                    put_byte(new, ',');  /* add a comma */
                }
            }

            /*
             * Now _if_ this key matches, we'll enter it in the new
             * format. If not, we'll assume something odd went
             * wrong, and hyper-cautiously do nothing.
             */
            if (!strcmp(new->s, key)) {
                put_reg_sz(rkey, regname->s, new->s);
                otherstr = strbuf_to_str(new);
            } else {
                strbuf_free(new);
            }
        }

        sfree(oldstyle);
    }

    close_regkey(rkey);

    int compare = otherstr ? strcmp(otherstr, key) : -1;

    sfree(otherstr);
    strbuf_free(regname);

    if (!otherstr)
        return 1;                      /* key does not exist in registry */
    else if (compare)
        return 2;                      /* key is different in registry */
    else
        return 0;                      /* key matched OK in registry */
}

bool have_ssh_host_key(const char *hostname, int port,
                       const char *keytype)
{
    /*
     * If we have a host key, check_stored_host_key will return 0 or 2.
     * If we don't have one, it'll return 1.
     */
    return check_stored_host_key(hostname, port, keytype, "") != 1;
}

void store_host_key(Seat *seat, const char *hostname, int port,
                    const char *keytype, const char *key)
{
    strbuf *regname = strbuf_new();
    hostkey_regname(regname, hostname, port, keytype);

    HKEY rkey = create_regkey(HKEY_CURRENT_USER,
                              PUTTY_REG_POS "\\SshHostKeys");
    if (rkey) {
        put_reg_sz(rkey, regname->s, key);
        close_regkey(rkey);
    } /* else key does not exist in registry */

    strbuf_free(regname);
}

struct host_ca_enum {
    HKEY key;
    int i;
};

host_ca_enum *enum_host_ca_start(void)
{
    host_ca_enum *e;
    HKEY key;

    if (!(key = open_regkey_ro(HKEY_CURRENT_USER, host_ca_key)))
        return NULL;

    e = snew(host_ca_enum);
    e->key = key;
    e->i = 0;

    return e;
}

bool enum_host_ca_next(host_ca_enum *e, strbuf *sb)
{
    char *regbuf = enum_regkey(e->key, e->i);
    if (!regbuf)
        return false;

    unescape_registry_key(regbuf, sb);
    sfree(regbuf);
    e->i++;
    return true;
}

void enum_host_ca_finish(host_ca_enum *e)
{
    close_regkey(e->key);
    sfree(e);
}

host_ca *host_ca_load(const char *name)
{
    strbuf *sb;
    const char *s;

    sb = strbuf_new();
    escape_registry_key(name, sb);
    HKEY rkey = open_regkey_ro(HKEY_CURRENT_USER, host_ca_key, sb->s);
    strbuf_free(sb);

    if (!rkey)
        return NULL;

    host_ca *hca = host_ca_new();
    hca->name = dupstr(name);

    DWORD val;

    if ((s = get_reg_sz(rkey, "PublicKey")) != NULL)
        hca->ca_public_key = base64_decode_sb(ptrlen_from_asciz(s));

    if ((s = get_reg_sz(rkey, "Validity")) != NULL) {
        hca->validity_expression = strbuf_to_str(
            percent_decode_sb(ptrlen_from_asciz(s)));
    } else if ((sb = get_reg_multi_sz(rkey, "MatchHosts")) != NULL) {
        BinarySource src[1];
        BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(sb));
        CertExprBuilder *eb = cert_expr_builder_new();

        const char *wc;
        while (wc = get_asciz(src), !get_err(src))
            cert_expr_builder_add(eb, wc);

        hca->validity_expression = cert_expr_expression(eb);
        cert_expr_builder_free(eb);
    }

    if (get_reg_dword(rkey, "PermitRSASHA1", &val))
        hca->opts.permit_rsa_sha1 = val;
    if (get_reg_dword(rkey, "PermitRSASHA256", &val))
        hca->opts.permit_rsa_sha256 = val;
    if (get_reg_dword(rkey, "PermitRSASHA512", &val))
        hca->opts.permit_rsa_sha512 = val;

    close_regkey(rkey);
    return hca;
}

char *host_ca_save(host_ca *hca)
{
    if (!*hca->name)
        return dupstr("CA 记录必须有一个名称");

    strbuf *sb = strbuf_new();
    escape_registry_key(hca->name, sb);
    HKEY rkey = create_regkey(HKEY_CURRENT_USER, host_ca_key, sb->s);
    if (!rkey) {
        char *err = dupprintf("无法创建注册表主键\n"
                              "HKEY_CURRENT_USER\\%s\\%s", host_ca_key, sb->s);
        strbuf_free(sb);
        return err;
    }
    strbuf_free(sb);

    strbuf *base64_pubkey = base64_encode_sb(
        ptrlen_from_strbuf(hca->ca_public_key), 0);
    put_reg_sz(rkey, "PublicKey", base64_pubkey->s);
    strbuf_free(base64_pubkey);

    strbuf *validity = percent_encode_sb(
        ptrlen_from_asciz(hca->validity_expression), NULL);
    put_reg_sz(rkey, "Validity", validity->s);
    strbuf_free(validity);

    put_reg_dword(rkey, "PermitRSASHA1", hca->opts.permit_rsa_sha1);
    put_reg_dword(rkey, "PermitRSASHA256", hca->opts.permit_rsa_sha256);
    put_reg_dword(rkey, "PermitRSASHA512", hca->opts.permit_rsa_sha512);

    close_regkey(rkey);
    return NULL;
}

char *host_ca_delete(const char *name)
{
    HKEY rkey = open_regkey_rw(HKEY_CURRENT_USER, host_ca_key);
    if (!rkey)
        return NULL;

    strbuf *sb = strbuf_new();
    escape_registry_key(name, sb);
    del_regkey(rkey, sb->s);
    strbuf_free(sb);

    return NULL;
}

/*
 * Open (or delete) the random seed file.
 */
enum { DEL, OPEN_R, OPEN_W };
static bool try_random_seed(char const *path, int action, HANDLE *ret)
{
    wchar_t *wpath = dup_mb_to_wc(CP_UTF8, path);

    if (action == DEL) {
        if (!DeleteFileW(wpath) && GetLastError() != ERROR_FILE_NOT_FOUND) {
            nonfatal("无法删除 '%s': %s", path,
                     win_strerror(GetLastError()));
        }
        sfree(wpath);
        *ret = INVALID_HANDLE_VALUE;
        return false;                  /* so we'll do the next ones too */
    }

    *ret = CreateFileW(wpath,
                       action == OPEN_W ? GENERIC_WRITE : GENERIC_READ,
                       action == OPEN_W ? 0 : (FILE_SHARE_READ |
                                               FILE_SHARE_WRITE),
                       NULL,
                       action == OPEN_W ? CREATE_ALWAYS : OPEN_EXISTING,
                       action == OPEN_W ? FILE_ATTRIBUTE_NORMAL : 0,
                       NULL);
    sfree(wpath);

    return (*ret != INVALID_HANDLE_VALUE);
}

static bool try_random_seed_and_free(char *path, int action, HANDLE *hout)
{
    bool retd = try_random_seed(path, action, hout);
    sfree(path);
    return retd;
}

static HANDLE access_random_seed(int action)
{
    HANDLE rethandle;

    /*
     * Iterate over a selection of possible random seed paths until
     * we find one that works.
     *
     * We do this iteration separately for reading and writing,
     * meaning that we will automatically migrate random seed files
     * if a better location becomes available (by reading from the
     * best location in which we actually find one, and then
     * writing to the best location in which we can _create_ one).
     */

    /*
     * First, try the location specified by the user in the
     * Registry, if any.
     */
    {
        HKEY rkey = open_regkey_ro(HKEY_CURRENT_USER, PUTTY_REG_POS);
        if (rkey) {
            char *regpath = get_reg_sz(rkey, "RandSeedFile");
            close_regkey(rkey);
            if (regpath) {
                bool success = try_random_seed(regpath, action, &rethandle);
                sfree(regpath);
                if (success)
                    return rethandle;
            }
        }
    }

    /*
     * Next, try the user's local Application Data directory,
     * followed by their non-local one. This is found using the
     * SHGetFolderPath function, which won't be present on all
     * versions of Windows.
     */
    if (!tried_shgetfolderpath) {
        /* This is likely only to bear fruit on systems with IE5+
         * installed, or WinMe/2K+. There is some faffing with
         * SHFOLDER.DLL we could do to try to find an equivalent
         * on older versions of Windows if we cared enough.
         * However, the invocation below requires IE5+ anyway,
         * so stuff that. */
        shell32_module = load_system32_dll("shell32.dll");
        GET_WINDOWS_FUNCTION(shell32_module, SHGetFolderPathW);
        tried_shgetfolderpath = true;
    }
    if (p_SHGetFolderPathW) {
        wchar_t wprofile[MAX_PATH + 1];
        char *profile;
        if (SUCCEEDED(p_SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA,
                                         NULL, SHGFP_TYPE_CURRENT, wprofile))) {
            profile = dup_wc_to_mb(CP_UTF8, wprofile, "?");
            if (try_random_seed_and_free(dupcat(profile, "\\PUTTY.RND"),
                                         action, &rethandle)) {
                sfree(profile);
                return rethandle;
            }
            sfree(profile);
        }

        if (SUCCEEDED(p_SHGetFolderPathW(NULL, CSIDL_APPDATA,
                                         NULL, SHGFP_TYPE_CURRENT, wprofile))) {
            profile = dup_wc_to_mb(CP_UTF8, wprofile, "?");
            if (try_random_seed_and_free(dupcat(profile, "\\PUTTY.RND"),
                                         action, &rethandle)) {
                sfree(profile);
                return rethandle;
            }
            sfree(profile);
        }
    }

    /*
     * Failing that, try %HOMEDRIVE%%HOMEPATH% as a guess at the
     * user's home directory.
     */
    {
        wchar_t wdrv[MAX_PATH], wpath[MAX_PATH];

        DWORD drvlen = GetEnvironmentVariableW(L"HOMEDRIVE", wdrv,
                                               lenof(wdrv));
        DWORD pathlen = GetEnvironmentVariableW(L"HOMEPATH", wpath,
                                                lenof(wpath));

        /* We permit %HOMEDRIVE% to expand to an empty string, but if
         * %HOMEPATH% does that, we abort the attempt. Same if either
         * variable overflows its buffer. */
        if (drvlen == 0)
            wdrv[0] = L'\0';

        if (drvlen < lenof(wdrv) && pathlen < lenof(wpath) && pathlen > 0) {
            char *drv = dup_wc_to_mb(CP_UTF8, wdrv, "?");
            char *path = dup_wc_to_mb(CP_UTF8, wpath, "?");
            bool ok = try_random_seed_and_free(
                dupcat(drv, path, "\\PUTTY.RND"), action, &rethandle);
            sfree(drv);
            sfree(path);
            if (ok)
                return rethandle;
        }
    }

    /*
     * And finally, fall back to C:\WINDOWS.
     */
    {
        wchar_t wwindir[MAX_PATH];
        DWORD len = GetWindowsDirectoryW(wwindir, lenof(wwindir));
        if (len < lenof(wwindir)) {
            char *windir = dup_wc_to_mb(CP_UTF8, wwindir, "?");
            bool ok = try_random_seed_and_free(
                dupcat(windir, "\\PUTTY.RND"), action, &rethandle);
            sfree(windir);
            if (ok)
                return rethandle;
        }
    }

    /*
     * If even that failed, give up.
     */
    return INVALID_HANDLE_VALUE;
}

void read_random_seed(noise_consumer_t consumer)
{
    HANDLE seedf = access_random_seed(OPEN_R);

    if (seedf != INVALID_HANDLE_VALUE) {
        while (1) {
            char buf[1024];
            DWORD len;

            if (ReadFile(seedf, buf, sizeof(buf), &len, NULL) && len)
                consumer(buf, len);
            else
                break;
        }
        CloseHandle(seedf);
    }
}

void write_random_seed(void *data, int len)
{
    HANDLE seedf = access_random_seed(OPEN_W);

    if (seedf != INVALID_HANDLE_VALUE) {
        DWORD lenwritten;

        WriteFile(seedf, data, len, &lenwritten, NULL);
        CloseHandle(seedf);
    }
}

/*
 * Internal function supporting the jump list registry code. All the
 * functions to add, remove and read the list have substantially
 * similar content, so this is a generalisation of all of them which
 * transforms the list in the registry by prepending 'add' (if
 * non-null), removing 'rem' from what's left (if non-null), and
 * returning the resulting concatenated list of strings in 'out' (if
 * non-null).
 */
static int transform_jumplist_registry(
    const char *add, const char *rem, char **out)
{
    HKEY rkey = create_regkey(HKEY_CURRENT_USER, reg_jumplist_key);
    if (!rkey)
        return JUMPLISTREG_ERROR_KEYOPENCREATE_FAILURE;

    /* Get current list of saved sessions in the registry. */
    strbuf *oldlist = get_reg_multi_sz(rkey, reg_jumplist_value);
    if (!oldlist) {
        /* Start again with the empty list. */
        oldlist = strbuf_new();
        put_data(oldlist, "\0\0", 2);
    }

    /*
     * Modify the list, if we're modifying.
     */
    bool write_failure = false;
    if (add || rem) {
        BinarySource src[1];
        BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(oldlist));
        strbuf *newlist = strbuf_new();

        /* First add the new item to the beginning of the list. */
        if (add)
            put_asciz(newlist, add);

        /* Now add the existing list, taking care to leave out the removed
         * item, if it was already in the existing list. */
        while (true) {
            const char *olditem = get_asciz(src);
            if (get_err(src))
                break;

            if (!rem || strcmp(olditem, rem) != 0) {
                /* Check if this is a valid session, otherwise don't add. */
                settings_r *psettings_tmp = open_settings_r(olditem);
                if (psettings_tmp != NULL) {
                    close_settings_r(psettings_tmp);
                    put_asciz(newlist, olditem);
                }
            }
        }

        /* Save the new list to the registry. */
        write_failure = !put_reg_multi_sz(rkey, reg_jumplist_value, newlist);

        strbuf_free(oldlist);
        oldlist = newlist;
    }

    close_regkey(rkey);

    if (out && !write_failure)
        *out = strbuf_to_str(oldlist);
    else
        strbuf_free(oldlist);

    if (write_failure)
        return JUMPLISTREG_ERROR_VALUEWRITE_FAILURE;
    else
        return JUMPLISTREG_OK;
}

/* Adds a new entry to the jumplist entries in the registry. */
int add_to_jumplist_registry(const char *item)
{
    return transform_jumplist_registry(item, item, NULL);
}

/* Removes an item from the jumplist entries in the registry. */
int remove_from_jumplist_registry(const char *item)
{
    return transform_jumplist_registry(NULL, item, NULL);
}

/* Returns the jumplist entries from the registry. Caller must free
 * the returned pointer. */
char *get_jumplist_registry_entries (void)
{
    char *list_value;

    if (transform_jumplist_registry(NULL,NULL,&list_value) != JUMPLISTREG_OK) {
        list_value = snewn(2, char);
        *list_value = '\0';
        *(list_value + 1) = '\0';
    }
    return list_value;
}

/* ----------------------------------------------------------------------
 * Recent connection history: host names / IP addresses the user has
 * tried to connect to, stored under a separate registry key, most
 * recent first. Each entry keeps the port it was last used on, so
 * picking one from the list restores both boxes.
 */

/* ----------------------------------------------------------------------
 * cn: 历史会话密码的落盘加解密。
 *
 * 主人要求把密码随会话一起记住，可注册表是明文可读的 —— 直接写进去
 * 等于把口令挂在墙上，随便一个 regedit 或者导出的 .reg 文件就全泄了。
 * 所以用 Windows 自带的 DPAPI（CryptProtectData）按「当前用户」加密：
 * 密文只有同一台机器上的同一个用户能解开，注册表被导出、被别的账户
 * 读到都只是一串字节。
 *
 * 落盘格式：dpapi1: + base64(DPAPI 密文)。前缀标识版本，日后换算法好
 * 认。任何一步失败（拿不到 crypt32、解密被拒、数据损坏、换用户换机器）
 * 一律当作「没有密码」，绝不退回明文存储。
 */

static const char *const cn_pw_prefix = "dpapi1:";
#define CN_PW_PREFIX_LEN 7

static HMODULE crypt32_module = NULL;
DECL_WINDOWS_FUNCTION(static, BOOL, CryptProtectData,
                      (DATA_BLOB *, LPCWSTR, DATA_BLOB *, PVOID,
                       CRYPTPROTECT_PROMPTSTRUCT *, DWORD, DATA_BLOB *));
DECL_WINDOWS_FUNCTION(static, BOOL, CryptUnprotectData,
                      (DATA_BLOB *, LPWSTR *, DATA_BLOB *, PVOID,
                       CRYPTPROTECT_PROMPTSTRUCT *, DWORD, DATA_BLOB *));

static void cn_crypt32_init(void)
{
    if (crypt32_module)
        return;
    crypt32_module = load_system32_dll("crypt32.dll");
    if (!crypt32_module)
        return;
    GET_WINDOWS_FUNCTION(crypt32_module, CryptProtectData);
    GET_WINDOWS_FUNCTION(crypt32_module, CryptUnprotectData);
}

/*
 * 明文 → 可写注册表的密文串。空密码返回空串；加密失败同样返回空串
 * （宁可不记密码，也不明文落盘）。
 */
static char *cn_seal_password(const char *plain)
{
    DATA_BLOB in, out;
    strbuf *b64;
    char *ret;

    if (!plain || !*plain)
        return dupstr("");

    cn_crypt32_init();
    if (!p_CryptProtectData)
        return dupstr("");

    /*
     * 连结尾的 NUL 一起加密：解出来天然是个以 NUL 结尾的 C 字符串，
     * 调用方不必再猜长度。
     */
    in.pbData = (BYTE *)plain;
    in.cbData = (DWORD)strlen(plain) + 1;
    out.pbData = NULL;
    out.cbData = 0;
    if (!p_CryptProtectData(&in, L"PuTTY-cn 会话密码", NULL, NULL, NULL,
                            CRYPTPROTECT_UI_FORBIDDEN, &out))
        return dupstr("");

    b64 = base64_encode_sb(make_ptrlen(out.pbData, out.cbData), 0);
    ret = dupprintf("%s%s", cn_pw_prefix, b64->s);
    strbuf_free(b64);

    smemclr(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return ret;
}

/*
 * 注册表里的密文串 → 明文（UTF-8，caller frees）。认不出来、解不开、
 * 数据坏了，一律返回空串。
 */
static char *cn_unseal_password(const char *stored)
{
    DATA_BLOB in, out;
    unsigned char *bin;
    size_t len, i, got = 0;
    char *ret;

    if (!stored || !*stored)
        return dupstr("");
    if (strncmp(stored, cn_pw_prefix, CN_PW_PREFIX_LEN) != 0)
        return dupstr("");          /* 不认识的格式，当没密码 */

    cn_crypt32_init();
    if (!p_CryptUnprotectData)
        return dupstr("");

    stored += CN_PW_PREFIX_LEN;
    len = strlen(stored);
    if (len == 0 || len % 4 != 0)
        return dupstr("");

    bin = snewn(len / 4 * 3 + 1, unsigned char);
    for (i = 0; i < len; i += 4) {
        int n = base64_decode_atom(stored + i, bin + got);
        if (n <= 0) {               /* 非法 base64 */
            sfree(bin);
            return dupstr("");
        }
        got += n;
    }

    in.pbData = bin;
    in.cbData = (DWORD)got;
    out.pbData = NULL;
    out.cbData = 0;
    if (!p_CryptUnprotectData(&in, NULL, NULL, NULL, NULL,
                              CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        sfree(bin);
        return dupstr("");
    }
    sfree(bin);

    ret = snewn(out.cbData + 1, char);
    memcpy(ret, out.pbData, out.cbData);
    ret[out.cbData] = '\0';

    smemclr(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return ret;
}

static const char *const recent_hosts_key = PUTTY_REG_POS "\\RecentHosts";
#define MAX_RECENT_HOSTS 20

struct recent_conn *get_recent_conns(int *count)
{
    HKEY key;
    struct recent_conn *list = NULL;
    int n = 0;

    *count = 0;
    if (RegOpenKeyEx(HKEY_CURRENT_USER, recent_hosts_key, 0,
                     KEY_READ, &key) != ERROR_SUCCESS)
        return NULL;

    while (n < MAX_RECENT_HOSTS) {
        char valname[16];
        char *host, *username, *folder, *label, *password;
        DWORD portval;
        int port = 0;

        /*
         * cn: 值数据一律走 get_reg_sz / get_reg_dword —— 它们是 Reg*W
         * 加显式 UTF-8 转换，中文会话名不再经过进程代码页。
         */
        snprintf(valname, sizeof(valname), "%d", n);
        host = get_reg_sz(key, valname);
        if (!host)
            break;

        /*
         * Entries written before ports were tracked have no companion
         * value, so they simply come back with port 0 and the caller
         * leaves the port box alone.
         */
        snprintf(valname, sizeof(valname), "%d.port", n);
        if (get_reg_dword(key, valname, &portval))
            port = (int)portval;

        /*
         * 用户名与端口同构：旧条目没有 N.user 值，读回来按空串处理，
         * 回填时用户名框保持不动。
         */
        snprintf(valname, sizeof(valname), "%d.user", n);
        username = get_reg_sz(key, valname);
        if (!username)
            username = dupstr("");

        /*
         * cn: 所属目录。旧条目没有 N.folder，读回来按空串处理 ——
         * 未归类，直接挂在列表根部。
         */
        snprintf(valname, sizeof(valname), "%d.folder", n);
        folder = get_reg_sz(key, valname);
        if (!folder)
            folder = dupstr("");

        /*
         * cn: 用户起的显示名。旧条目没有 N.label，读回来按空串处理 ——
         * 显示真实主机名。
         */
        snprintf(valname, sizeof(valname), "%d.label", n);
        label = get_reg_sz(key, valname);
        if (!label)
            label = dupstr("");

        /*
         * cn: 登录密码，落盘时是 DPAPI 密文，这里解回明文。旧条目没有
         * N.password，或者密文解不开（换了用户/机器），都按空串处理 ——
         * 配置框的密码栏留空，用户重新填一次即可。
         */
        snprintf(valname, sizeof(valname), "%d.password", n);
        {
            char *sealed = get_reg_sz(key, valname);
            password = cn_unseal_password(sealed);
            if (sealed)
                sfree(sealed);
        }

        /*
         * cn: 连接类型。旧条目没有 N.protocol 值，读回 0 = 未记录，
         * 回填时保持当前选择不动；Telnet 条目必须带着协议走。
         */
        list = sresize(list, n+1, struct recent_conn);
        list[n].host = host;
        list[n].port = port;
        snprintf(valname, sizeof(valname), "%d.protocol", n);
        {
            DWORD protval;
            list[n].protocol =
                get_reg_dword(key, valname, &protval) ? (int)protval : 0;
        }
        /*
         * cn: 上次连接有没有勾「记录日志」。旧条目没有 N.logging，
         * 读回 0 = 未记录，回填时保持不勾选 —— 与旧行为一致。
         */
        snprintf(valname, sizeof(valname), "%d.logging", n);
        {
            DWORD logval;
            list[n].logging =
                get_reg_dword(key, valname, &logval) ? (int)logval : 0;
        }
        list[n].username = username;
        list[n].folder = folder;
        list[n].label = label;
        list[n].password = password;
        n++;
    }
    RegCloseKey(key);
    *count = n;
    return list;
}

static void put_recent_conns(struct recent_conn *list, int n)
{
    HKEY key;
    int i;

    RegDeleteKey(HKEY_CURRENT_USER, recent_hosts_key);
    if (RegCreateKeyEx(HKEY_CURRENT_USER, recent_hosts_key, 0, NULL, 0,
                       KEY_ALL_ACCESS, NULL, &key, NULL) != ERROR_SUCCESS)
        return;
    for (i = 0; i < n; i++) {
        char valname[16];

        /* cn: 写入同样走 put_reg_sz / put_reg_dword，按 UTF-8 显式编码。 */
        snprintf(valname, sizeof(valname), "%d", i);
        put_reg_sz(key, valname, list[i].host);
        if (list[i].port > 0) {
            snprintf(valname, sizeof(valname), "%d.port", i);
            put_reg_dword(key, valname, (DWORD)list[i].port);
        }
        /*
         * cn: 连接类型非 0 才落盘，0（未记录/旧条目）不写值 —— 与端口
         * 同构，读回时按 0 处理，回填保持当前选择。
         */
        if (list[i].protocol > 0) {
            snprintf(valname, sizeof(valname), "%d.protocol", i);
            put_reg_dword(key, valname, (DWORD)list[i].protocol);
        }
        /*
         * cn: 「记录日志」非 0 才落盘 —— 与协议同构，未勾选不写值，
         * 读回 0 即保持不勾选。不勾的条目完全等同旧条目。
         */
        if (list[i].logging > 0) {
            snprintf(valname, sizeof(valname), "%d.logging", i);
            put_reg_dword(key, valname, (DWORD)list[i].logging);
        }
        /* 用户名非空才落盘；空值不写，读回自然按旧条目处理。 */
        if (list[i].username && list[i].username[0]) {
            snprintf(valname, sizeof(valname), "%d.user", i);
            put_reg_sz(key, valname, list[i].username);
        }
        /* cn: 同理，未归类的条目不写 N.folder。 */
        if (list[i].folder && list[i].folder[0]) {
            snprintf(valname, sizeof(valname), "%d.folder", i);
            put_reg_sz(key, valname, list[i].folder);
        }
        /* cn: 没改过名的条目不写 N.label。 */
        if (list[i].label && list[i].label[0]) {
            snprintf(valname, sizeof(valname), "%d.label", i);
            put_reg_sz(key, valname, list[i].label);
        }
        /*
         * cn: 密码经 DPAPI 加密后落盘。空密码不写值 —— 旧条目天然就是
         * 这个形态。cn_seal_password 拿不到 crypt32 时也返回空串，宁可
         * 不记密码，也绝不写明文。
         */
        if (list[i].password && list[i].password[0]) {
            char *sealed = cn_seal_password(list[i].password);
            if (sealed[0]) {
                snprintf(valname, sizeof(valname), "%d.password", i);
                put_reg_sz(key, valname, sealed);
            }
            sfree(sealed);
        }
    }
    RegCloseKey(key);
}

void add_recent_conn(const char *host, int port, const char *username,
                     const char *password, int protocol, int logging)
{
    int n, i, j;
    struct recent_conn *old, *newlist;
    const char *user = (username ? username : "");
    const char *inherited = "";
    const char *inherited_label = "";
    const char *inherited_password = "";

    if (!host || !*host)
        return;
    old = get_recent_conns(&n);
    /*
     * cn: 同一会话再次连接时保留它原有的目录归属 —— 重连一次就被踢
     * 回未归类，用户得重新归类一遍，属于纯粹的意外。显示名同理。
     */
    for (i = 0; i < n; i++)
        if (!strcmp(old[i].host, host) && old[i].port == port &&
            !strcmp(old[i].username, user)) {
            inherited = old[i].folder;
            inherited_label = old[i].label;
            inherited_password = old[i].password;
            break;
        }
    newlist = snewn(n+1, struct recent_conn);
    j = 0;
    newlist[j].host = dupstr(host);
    newlist[j].port = port;
    /*
     * cn: 连接类型以本次连接为准 —— 同一 host:port 换了协议（比如从
     * SSH 改成 Telnet），记录必须跟着变，否则下一条目还是旧协议。
     * 参数 <= 0 视为调用方不知道（保持 0 = 未记录），不做继承。
     */
    newlist[j].protocol = (protocol > 0) ? protocol : 0;
    /*
     * cn: 「记录日志」不再持久化（2026-11-19 主人定：默认关闭）。
     * 日志是每次连接现决定的一次性意愿，此前把它存进历史条目，
     * 导致下次加载会话时又自动勾上。这里一律写 0 —— put_recent_conns
     * 见 logging<=0 就不会写 %d.logging 值，旧条目里的残留也会被覆盖清零。
     * 参数 logging 保留是为了不动调用方签名，语义上忽略它。
     */
    (void)logging;
    newlist[j].logging = 0;
    newlist[j].username = dupstr(user);
    newlist[j].folder = dupstr(inherited);
    newlist[j].label = dupstr(inherited_label);
    /*
     * cn: password 为 NULL 表示调用方不知道这次用的什么密码（比如从
     * 命令行启动），沿用条目里原有的；非 NULL 一律以它为准 —— 空串
     * 就是用户把密码框清空了，得真的清掉，不能把旧密码又捞回来。
     */
    newlist[j].password = dupstr(password ? password : inherited_password);
    j++;
    for (i = 0; i < n && j < MAX_RECENT_HOSTS; i++) {
        /* Same host on a different port is a separate entry: the two
         * connections are not interchangeable. 用户名同理。 */
        if (!strcmp(old[i].host, host) && old[i].port == port &&
            !strcmp(old[i].username, user))
            continue;
        newlist[j].host = dupstr(old[i].host);
        newlist[j].port = old[i].port;
        newlist[j].protocol = old[i].protocol;
        newlist[j].logging = 0;  /* cn: 记录日志不再持久化，旧值不继承 */
        newlist[j].username = dupstr(old[i].username);
        newlist[j].folder = dupstr(old[i].folder);
        newlist[j].label = dupstr(old[i].label);
        newlist[j].password = dupstr(old[i].password);
        j++;
    }
    put_recent_conns(newlist, j);
    /* free_recent_conns 释放各元素后连数组本身一起释放，别再 sfree。 */
    free_recent_conns(newlist, j);
    free_recent_conns(old, n);
}

void del_recent_conn(const char *host, int port, const char *username)
{
    int n, i, j = 0;
    struct recent_conn *old = get_recent_conns(&n);
    struct recent_conn *newlist = snewn(n+1, struct recent_conn);
    const char *user = (username ? username : "");

    for (i = 0; i < n; i++) {
        if (!strcmp(old[i].host, host) && old[i].port == port &&
            !strcmp(old[i].username, user))
            continue;
        newlist[j].host = dupstr(old[i].host);
        newlist[j].port = old[i].port;
        /*
         * cn: 删掉别的条目时，保留项的这两个值必须跟着复制 —— 漏一个
         * 就等于「删 A 顺手把 B 的协议和日志开关抹了」。协议这处早先
         * 就漏过，2026-11-16 随日志开关一起补齐。
         */
        newlist[j].protocol = old[i].protocol;
        newlist[j].logging = 0;  /* cn: 记录日志不再持久化，旧值不继承 */
        newlist[j].username = dupstr(old[i].username);
        newlist[j].folder = dupstr(old[i].folder);
        newlist[j].label = dupstr(old[i].label);
        newlist[j].password = dupstr(old[i].password);
        j++;
    }
    put_recent_conns(newlist, j);
    free_recent_conns(newlist, j);
    free_recent_conns(old, n);
}

void free_recent_conns(struct recent_conn *list, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        sfree(list[i].host);
        sfree(list[i].username);
        sfree(list[i].folder);
        sfree(list[i].label);
        /*
         * cn: 密码是明文，释放前先抹掉再交还堆，省得它留在刚释放的
         * 内存里等着被别的东西读走。
         */
        if (list[i].password) {
            smemclr(list[i].password, strlen(list[i].password));
            sfree(list[i].password);
        }
    }
    sfree(list);
}

/* ----------------------------------------------------------------------
 * cn: 会话目录。
 *
 * 单独一个注册表键（RecentFolders），每个目录一行 REG_SZ：值名是序号、
 * 数据是目录名，顺序即显示顺序。不能塞进 RecentHosts —— 历史列表的
 * 写入是「整键删除再重建」，目录跟着进去会被连带抹掉。
 */

static const char *const recent_folders_key = PUTTY_REG_POS "\\RecentFolders";
#define MAX_RECENT_FOLDERS 20
#define MAX_FOLDER_NAME 64

/*
 * 目录名比较：ASCII 大小写不敏感，非 ASCII 字节按原样比。
 *
 * 用户不会觉得「Work」和「work」是两个目录，重名检查必须按同一个名字
 * 算；中文名是 UTF-8 多字节，逐字节比较即可，不需要也不应该做区域
 * 相关的字符折叠。
 */
static bool folder_names_equal(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z')
            ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb)
            return false;
        a++;
        b++;
    }
    return *a == *b;
}

/* 目录名合法性：非空、不超长、不含制表符与换行（列表靠 \t 分列）。 */
static bool folder_name_ok(const char *name)
{
    if (!name || !*name)
        return false;
    if (strlen(name) >= MAX_FOLDER_NAME)
        return false;
    return !strpbrk(name, "\t\r\n");
}

char **get_recent_folders(int *count)
{
    HKEY key;
    char **list = NULL;
    int n = 0;

    *count = 0;
    if (RegOpenKeyEx(HKEY_CURRENT_USER, recent_folders_key, 0,
                     KEY_READ, &key) != ERROR_SUCCESS)
        return NULL;

    while (n < MAX_RECENT_FOLDERS) {
        char valname[16];
        char *value;

        /* cn: 目录名多半是中文，同样走 Reg*W + 显式 UTF-8 转换。 */
        snprintf(valname, sizeof(valname), "%d", n);
        value = get_reg_sz(key, valname);
        if (!value)
            break;
        if (!value[0]) {
            sfree(value);
            break;
        }
        list = sresize(list, n + 1, char *);
        list[n] = value;
        n++;
    }
    RegCloseKey(key);
    *count = n;
    return list;
}

void free_recent_folders(char **list, int count)
{
    int i;
    for (i = 0; i < count; i++)
        sfree(list[i]);
    sfree(list);
}

static void put_recent_folders(char **list, int n)
{
    HKEY key;
    int i;

    RegDeleteKey(HKEY_CURRENT_USER, recent_folders_key);
    if (n <= 0)
        return;
    if (RegCreateKeyEx(HKEY_CURRENT_USER, recent_folders_key, 0, NULL, 0,
                       KEY_ALL_ACCESS, NULL, &key, NULL) != ERROR_SUCCESS)
        return;
    for (i = 0; i < n; i++) {
        char valname[16];
        snprintf(valname, sizeof(valname), "%d", i);
        put_reg_sz(key, valname, list[i]);
    }
    RegCloseKey(key);
}

bool add_recent_folder(const char *name)
{
    int nf, i;
    char **folders;

    if (!folder_name_ok(name))
        return false;
    folders = get_recent_folders(&nf);
    for (i = 0; i < nf; i++)
        if (folder_names_equal(folders[i], name)) {
            free_recent_folders(folders, nf);
            return false;
        }
    if (nf >= MAX_RECENT_FOLDERS) {
        free_recent_folders(folders, nf);
        return false;
    }
    folders = sresize(folders, nf + 1, char *);
    folders[nf] = dupstr(name);
    put_recent_folders(folders, nf + 1);
    free_recent_folders(folders, nf + 1);
    return true;
}

bool rename_recent_folder(const char *oldname, const char *newname)
{
    int nf, n, i;
    char **folders;
    struct recent_conn *conns;
    bool found = false;

    if (!folder_name_ok(oldname) || !folder_name_ok(newname))
        return false;

    folders = get_recent_folders(&nf);
    for (i = 0; i < nf; i++) {
        if (!strcmp(folders[i], oldname)) {
            found = true;
        } else if (folder_names_equal(folders[i], newname)) {
            /* 与别的目录重名。一级目录没有消歧手段，只能拒绝。 */
            free_recent_folders(folders, nf);
            return false;
        }
    }
    if (!found) {
        free_recent_folders(folders, nf);
        return false;
    }
    /* 只改大小写也算改名成功，但目录表与归属都不必重写。 */
    if (!strcmp(oldname, newname)) {
        free_recent_folders(folders, nf);
        return true;
    }

    for (i = 0; i < nf; i++)
        if (!strcmp(folders[i], oldname)) {
            char *dup = dupstr(newname);
            sfree(folders[i]);
            folders[i] = dup;
        }
    put_recent_folders(folders, nf);
    free_recent_folders(folders, nf);

    /* 会话里存的是目录名，改名后要同步改写，否则整批条目失去归属。 */
    conns = get_recent_conns(&n);
    for (i = 0; i < n; i++)
        if (conns[i].folder && !strcmp(conns[i].folder, oldname)) {
            char *dup = dupstr(newname);
            sfree(conns[i].folder);
            conns[i].folder = dup;
        }
    if (n > 0)
        put_recent_conns(conns, n);
    free_recent_conns(conns, n);
    return true;
}

void del_recent_folder(const char *name)
{
    int nf, n, i, j = 0;
    char **folders;
    struct recent_conn *conns;

    if (!name || !*name)
        return;

    folders = get_recent_folders(&nf);
    for (i = 0; i < nf; i++) {
        if (!strcmp(folders[i], name))
            sfree(folders[i]);          /* 目录本身丢掉 */
        else
            folders[j++] = folders[i];  /* 原地压缩，前 j 个有效 */
    }
    put_recent_folders(folders, j);
    free_recent_folders(folders, j);

    /*
     * 目录下的会话不删，改回未归类：用户删的是「归类」，不是会话
     * 本身。真要删会话，列表下方有单独的删除按钮。
     */
    conns = get_recent_conns(&n);
    for (i = 0; i < n; i++)
        if (conns[i].folder && !strcmp(conns[i].folder, name)) {
            sfree(conns[i].folder);
            conns[i].folder = dupstr("");
        }
    if (n > 0)
        put_recent_conns(conns, n);
    free_recent_conns(conns, n);
}

void set_recent_conn_folder(const char *host, int port,
                            const char *username, const char *folder)
{
    int n, i;
    struct recent_conn *conns;
    const char *user = (username ? username : "");
    const char *dest = (folder ? folder : "");
    bool changed = false;

    if (!host || !*host)
        return;

    conns = get_recent_conns(&n);
    for (i = 0; i < n; i++) {
        if (!strcmp(conns[i].host, host) && conns[i].port == port &&
            !strcmp(conns[i].username, user)) {
            char *dup = dupstr(dest);
            sfree(conns[i].folder);
            conns[i].folder = dup;
            changed = true;
            break;
        }
    }
    if (changed)
        put_recent_conns(conns, n);
    free_recent_conns(conns, n);
}

/*
 * cn: 改一条会话的显示名。只动 label，host / port / username 原样保留，
 * 因此列表里换了名字之后，双击回填、实际连接的目标都不会变。
 */
void set_recent_conn_label(const char *host, int port,
                           const char *username, const char *label)
{
    int n, i;
    struct recent_conn *conns;
    const char *user = (username ? username : "");
    const char *shown = (label ? label : "");
    bool changed = false;

    if (!host || !*host)
        return;

    conns = get_recent_conns(&n);
    for (i = 0; i < n; i++) {
        if (!strcmp(conns[i].host, host) && conns[i].port == port &&
            !strcmp(conns[i].username, user)) {
            char *dup = dupstr(shown);
            sfree(conns[i].label);
            conns[i].label = dup;
            changed = true;
            break;
        }
    }
    if (changed)
        put_recent_conns(conns, n);
    free_recent_conns(conns, n);
}

/* ----------------------------------------------------------------------
 * Serial ports: the serial driver keeps a list of the ports it has
 * detected under HARDWARE\DEVICEMAP\SERIALCOMM, whose values are the
 * device paths and whose data are the COM names.
 */

char **get_serial_ports(int *count)
{
    HKEY key;
    char **ports = NULL;
    bool *bluetooth = NULL;
    int n = 0, index = 0;

    *count = 0;
    if (RegOpenKeyEx(HKEY_LOCAL_MACHINE,
                     "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0,
                     KEY_READ, &key) != ERROR_SUCCESS)
        return NULL;

    while (n < 64) {
        char valname[256], value[64];
        DWORD vnlen = sizeof(valname), size = sizeof(value), type;
        if (RegEnumValue(key, index++, valname, &vnlen, NULL, &type,
                         (BYTE *)value, &size) != ERROR_SUCCESS)
            break;
        if (type != REG_SZ)
            continue;
        value[sizeof(value)-1] = '\0';
        valname[sizeof(valname)-1] = '\0';
        if (strncmp(value, "COM", 3) != 0)
            continue;
        ports = sresize(ports, n+1, char *);
        bluetooth = sresize(bluetooth, n+1, bool);
        ports[n] = dupstr(value);
        /*
         * Bluetooth modems appear in this list too, but they aren't
         * wired console ports. Flag them so the caller's first choice
         * is a real one.
         */
        bluetooth[n] = (strstr(valname, "BthModem") != NULL);
        n++;
    }
    RegCloseKey(key);

    /*
     * Sort by port number, so COM2 precedes COM10, but keep the
     * Bluetooth virtual ports at the end.
     */
    {
        int i;
        for (i = 1; i < n; i++) {
            char *tmp = ports[i];
            bool tmpbt = bluetooth[i];
            int j = i - 1;
            while (j >= 0 &&
                   (bluetooth[j] > tmpbt ||
                    (bluetooth[j] == tmpbt &&
                     atoi(ports[j] + 3) > atoi(tmp + 3)))) {
                ports[j+1] = ports[j];
                bluetooth[j+1] = bluetooth[j];
                j--;
            }
            ports[j+1] = tmp;
            bluetooth[j+1] = tmpbt;
        }
    }
    sfree(bluetooth);

    *count = n;
    return ports;
}

void free_serial_ports(char **ports, int count)
{
    int i;
    for (i = 0; i < count; i++)
        sfree(ports[i]);
    sfree(ports);
}

bool serial_port_is_bluetooth(const char *port)
{
    HKEY key;
    bool ret = false;
    int index = 0;

    if (RegOpenKeyEx(HKEY_LOCAL_MACHINE,
                     "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0,
                     KEY_READ, &key) != ERROR_SUCCESS)
        return false;

    while (index < 64) {
        char valname[256], value[64];
        DWORD vnlen = sizeof(valname), size = sizeof(value), type;
        if (RegEnumValue(key, index++, valname, &vnlen, NULL, &type,
                         (BYTE *)value, &size) != ERROR_SUCCESS)
            break;
        if (type != REG_SZ)
            continue;
        value[sizeof(value)-1] = '\0';
        valname[sizeof(valname)-1] = '\0';
        if (strcmp(value, port) != 0)
            continue;
        ret = (strstr(valname, "BthModem") != NULL);
        break;
    }
    RegCloseKey(key);
    return ret;
}

/*
 * Recursively delete a registry key and everything under it.
 */
static void registry_recursive_remove(HKEY key)
{
    char *name;

    DWORD i = 0;
    while ((name = enum_regkey(key, i)) != NULL) {
        HKEY subkey = open_regkey_rw(key, name);
        if (subkey) {
            registry_recursive_remove(subkey);
            close_regkey(subkey);
        }
        del_regkey(key, name);
        sfree(name);
    }
}

void cleanup_all(void)
{
    /* ------------------------------------------------------------
     * Wipe out the random seed file, in all of its possible
     * locations.
     */
    access_random_seed(DEL);

    /* ------------------------------------------------------------
     * Ask Windows to delete any jump list information associated
     * with this installation of PuTTY.
     */
    clear_jumplist();

    /* ------------------------------------------------------------
     * Destroy all registry information associated with PuTTY.
     */

    /*
     * Open the main PuTTY registry key and remove everything in it.
     */
    HKEY key = open_regkey_rw(HKEY_CURRENT_USER, PUTTY_REG_POS);
    if (key) {
        registry_recursive_remove(key);
        close_regkey(key);
    }
    /*
     * Now open the parent key and remove the PuTTY main key. Once
     * we've done that, see if the parent key has any other
     * children.
     */
    if ((key = open_regkey_rw(HKEY_CURRENT_USER, PUTTY_REG_PARENT)) != NULL) {
        del_regkey(key, PUTTY_REG_PARENT_CHILD);
        char *name = enum_regkey(key, 0);
        close_regkey(key);

        /*
         * If the parent key had no other children, we must delete
         * it in its turn. That means opening the _grandparent_
         * key.
         */
        if (name) {
            sfree(name);
        } else {
            if ((key = open_regkey_rw(HKEY_CURRENT_USER,
                                      PUTTY_REG_GPARENT)) != NULL) {
                del_regkey(key, PUTTY_REG_GPARENT_CHILD);
                close_regkey(key);
            }
        }
    }
    /*
     * Now we're done.
     */
}
