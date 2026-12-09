/*
 * config.c - the platform-independent parts of the PuTTY
 * configuration box.
 */

#include <assert.h>
#include <stdlib.h>

#ifdef _WIN32
#include <shlobj.h>
#ifndef CSIDL_DESKTOPDIRECTORY
#define CSIDL_DESKTOPDIRECTORY 0x0010
#endif
#endif

#include "putty.h"
#include "dialog.h"
#include "storage.h"
#include "tree234.h"
#include "cn-highlight.h"             /* cn: 终端语法高亮的规则解析与校验 */
#include "windows/cn-moba-palette.h"  /* cn: 「从 MobaXterm 导入配色」 */
#include "windows/cn-passbox-icons.h"
#include "windows/sftpxfer.h"    /* cn: 连接前握手层探测 sftp_probe_ssh_connect */
#include "windows/cn-loading.h"  /* cn: 连接中的小转圈与勾叉（与文件传输共用） */

#define PRINTER_DISABLED_STRING "无（禁止打印）"

#define HOST_BOX_TITLE "主机名称（或 IP 地址）(N)"
#define PORT_BOX_TITLE "端口(P)"

/* cn: 列表重建时「别恢复选中」的哨兵（原定义在中部，过滤函数要先用到）。 */
#define CN_NO_SELECT        (0x7fffffff)

/*
 * cn: 会话页的按钮可用状态跟着主机名 / 端口 / 协议走，而这三个
 * 设置在主机名框、端口框、协议单选里都可能被改。这三处 handler
 * 定义在本文件靠前，按钮那套逻辑在靠后，先声明一下。
 */
static void cn_session_buttons_changed(dlgparam *dlg, Conf *conf);
/* cn: 会话历史过滤匹配函数（定义见下方）。 */
struct recent_conn;
static bool cn_recent_matches(const struct recent_conn *rc,
                              const char *filter);
/* cn: 会话历史刷新（定义见下方，主机名 handler 要用）。 */
struct sessionsaver_data;
static void refresh_history(struct sessionsaver_data *ssd, dlgparam *dlg,
                            int want_id);
/* cn: 由主机名框内容更新会话历史过滤（定义见下方）。 */
static void cn_filter_history_from_host(dlgparam *dlg, Conf *conf);

void conf_radiobutton_handler(dlgcontrol *ctrl, dlgparam *dlg,
                              void *data, int event)
{
    int button;
    Conf *conf = (Conf *)data;

    /*
     * For a standard radio button set, the context parameter gives
     * the primary key (CONF_foo), and the extra data per button
     * gives the value the target field should take if that button
     * is the one selected.
     */
    if (event == EVENT_REFRESH) {
        int val = conf_get_int(conf, ctrl->context.i);
        for (button = 0; button < ctrl->radio.nbuttons; button++)
            if (val == ctrl->radio.buttondata[button].i)
                break;
        /* We expected that `break' to happen, in all circumstances. */
        assert(button < ctrl->radio.nbuttons);
        dlg_radiobutton_set(ctrl, dlg, button);
    } else if (event == EVENT_VALCHANGE) {
        button = dlg_radiobutton_get(ctrl, dlg);
        assert(button >= 0 && button < ctrl->radio.nbuttons);
        conf_set_int(conf, ctrl->context.i,
                     ctrl->radio.buttondata[button].i);
    }
}

void conf_radiobutton_bool_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                   void *data, int event)
{
    int button;
    Conf *conf = (Conf *)data;

    /*
     * Same as conf_radiobutton_handler, but using conf_set_bool in
     * place of conf_set_int, because it's dealing with a bool-typed
     * config option.
     */
    if (event == EVENT_REFRESH) {
        int val = conf_get_bool(conf, ctrl->context.i);
        for (button = 0; button < ctrl->radio.nbuttons; button++)
            if (val == ctrl->radio.buttondata[button].i)
                break;
        /* We expected that `break' to happen, in all circumstances. */
        assert(button < ctrl->radio.nbuttons);
        dlg_radiobutton_set(ctrl, dlg, button);
    } else if (event == EVENT_VALCHANGE) {
        button = dlg_radiobutton_get(ctrl, dlg);
        assert(button >= 0 && button < ctrl->radio.nbuttons);
        conf_set_bool(conf, ctrl->context.i,
                      ctrl->radio.buttondata[button].i);
    }
}

#define CHECKBOX_INVERT (1<<30)
void conf_checkbox_handler(dlgcontrol *ctrl, dlgparam *dlg,
                           void *data, int event)
{
    int key;
    bool invert;
    Conf *conf = (Conf *)data;

    /*
     * For a standard checkbox, the context parameter gives the
     * primary key (CONF_foo), optionally ORed with CHECKBOX_INVERT.
     */
    key = ctrl->context.i;
    if (key & CHECKBOX_INVERT) {
        key &= ~CHECKBOX_INVERT;
        invert = true;
    } else
        invert = false;

    /*
     * C lacks a logical XOR, so the following code uses the idiom
     * (!a ^ !b) to obtain the logical XOR of a and b. (That is, 1
     * iff exactly one of a and b is nonzero, otherwise 0.)
     */

    if (event == EVENT_REFRESH) {
        bool val = conf_get_bool(conf, key);
        dlg_checkbox_set(ctrl, dlg, (!val ^ !invert));
    } else if (event == EVENT_VALCHANGE) {
        conf_set_bool(conf, key, !dlg_checkbox_get(ctrl,dlg) ^ !invert);
    }
}

const struct conf_editbox_handler_type conf_editbox_str = {.type = EDIT_STR};
const struct conf_editbox_handler_type conf_editbox_int = {.type = EDIT_INT};

void conf_editbox_handler(dlgcontrol *ctrl, dlgparam *dlg,
                          void *data, int event)
{
    /*
     * The standard edit-box handler expects the main `context' field
     * to contain the primary key. The secondary `context2' field is a
     * pointer to the struct conf_editbox_handler_type defined in
     * putty.h.
     */
    int key = ctrl->context.i;
    const struct conf_editbox_handler_type *type = ctrl->context2.cp;
    Conf *conf = (Conf *)data;

    if (type->type == EDIT_STR) {
        if (event == EVENT_REFRESH) {
            bool utf8;
            char *field = conf_get_str_ambi(conf, key, &utf8);
            if (utf8)
                dlg_editbox_set_utf8(ctrl, dlg, field);
            else
                dlg_editbox_set(ctrl, dlg, field);
        } else if (event == EVENT_VALCHANGE) {
            char *field = dlg_editbox_get_utf8(ctrl, dlg);
            if (!conf_try_set_utf8(conf, key, field)) {
                sfree(field);
                field = dlg_editbox_get(ctrl, dlg);
                conf_set_str(conf, key, field);
            }
            sfree(field);
        }
    } else {
        if (event == EVENT_REFRESH) {
            char str[80];
            int value = conf_get_int(conf, key);
            if (type->type == EDIT_INT)
                sprintf(str, "%d", value);
            else
                sprintf(str, "%g", (double)value / type->denominator);
            dlg_editbox_set(ctrl, dlg, str);
        } else if (event == EVENT_VALCHANGE) {
            char *str = dlg_editbox_get(ctrl, dlg);
            if (type->type == EDIT_INT)
                conf_set_int(conf, key, atoi(str));
            else
                conf_set_int(conf, key, (int)(type->denominator * atof(str)));
            sfree(str);
        }
    }
}

void conf_filesel_handler(dlgcontrol *ctrl, dlgparam *dlg,
                          void *data, int event)
{
    int key = ctrl->context.i;
    Conf *conf = (Conf *)data;

    if (event == EVENT_REFRESH) {
        dlg_filesel_set(
            ctrl, dlg, conf_get_filename(conf, key));
    } else if (event == EVENT_VALCHANGE) {
        Filename *filename = dlg_filesel_get(ctrl, dlg);
        if (key == CONF_keyfile) {
            /*
             * 私钥文件框特判：选中外部格式私钥时提示自动转换为
             * 同目录同名 PPK 并填入（见 windows/keyimport.c）。
             */
            Filename *ppk = NULL;
            if (keyimport_auto_convert(dlg_get_platform_window(dlg),
                                       filename, &ppk)) {
                conf_set_filename(conf, key, ppk);
                dlg_filesel_set(ctrl, dlg, ppk);
                filename_free(ppk);
                filename_free(filename);
                return;
            }
        }
        conf_set_filename(conf, key, filename);
        filename_free(filename);
    }
}

/*
 * 「导入并转换密钥」按钮：调起进程内的 puttygen 简化流程
 * （选外部私钥 → 同目录转出 PPK），转换成功后把生成的 PPK
 * 路径回填到「认证私钥文件」框。按钮的 context2 挂着同组
 * 私钥文件框控件，见证书页构建处。
 */
static void keyimport_button_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                     void *data, int event)
{
    if (event == EVENT_ACTION) {
        void *hwnd = dlg_get_platform_window(dlg);
        Filename *ppk = NULL;
        if (!keyimport_run(hwnd, &ppk))
            return;                      /* 取消或失败，保持原值 */

        Conf *conf = (Conf *)data;
        conf_set_filename(conf, CONF_keyfile, ppk);
        /* 让私钥框按新的 conf 值刷新显示（EVENT_REFRESH 路径） */
        dlgcontrol *keyfilesel = ctrl->context2.p;
        if (keyfilesel)
            dlg_refresh(keyfilesel, dlg);
        dlg_update_apply_buttons(dlg);
        filename_free(ppk);
    }
}

void conf_fontsel_handler(dlgcontrol *ctrl, dlgparam *dlg,
                          void *data, int event)
{
    int key = ctrl->context.i;
    Conf *conf = (Conf *)data;

    if (event == EVENT_REFRESH) {
        dlg_fontsel_set(
            ctrl, dlg, conf_get_fontspec(conf, key));
    } else if (event == EVENT_VALCHANGE) {
        FontSpec *fontspec = dlg_fontsel_get(ctrl, dlg);
        conf_set_fontspec(conf, key, fontspec);
        fontspec_free(fontspec);
    }
}

/*
 * Fill a serial-port combo box with the ports this machine actually
 * has. If the configured port is empty or absent from this machine,
 * fall back to the first one that is present, so a stale setting (a
 * COM number left over from another machine, say) doesn't leave the
 * box showing a port that can't be opened.
 */
/*
 * The port list shows each entry with a （物理）/（蓝牙） suffix. The
 * stored setting must remain a bare port name ("COM4"), so strip the
 * suffix whenever a list entry's text becomes a configuration value.
 */
static void strip_port_suffix(char *s)
{
    char *p = strstr(s, "（");
    if (p)
        *p = '\0';
}

/*
 * cn: 主机名框的语义是「主机」，不含 URL scheme。用户从浏览器地址栏
 * 复制内容时常常把 "https://" 一并粘进来，而 SSH 层会把唯一的冒号
 * 当作 host:port 分隔符，于是 "https://example.com" 被截成主机名
 * "https"，最后报出「主机不存在」这种毫无指向性的错误。这里在点击
 * 打开时就识别出协议前缀，直接给出明确提示，避免用户去怀疑 DNS。
 *
 * 只认 URI scheme 的形态（字母开头、后接字母数字/+/-/. 再接 "://"），
 * 因此 "example.com:2222" 这类合法的 host:port 写法不会被误判 —— 它
 * 冒号前没有 "//"。返回识别到的协议名（静态字符串），否则返回 NULL。
 */
static const char *hostbox_scheme_prefix(const char *host)
{
    const char *p = host;

    if (!p || !*p)
        return NULL;

    /* URI scheme 必须以字母开头。 */
    if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')))
        return NULL;

    p++;
    while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
           (*p >= '0' && *p <= '9') ||
           *p == '+' || *p == '-' || *p == '.')
        p++;

    /* 后面必须紧跟 "://"，否则不是 scheme 前缀。 */
    if (p[0] != ':' || p[1] != '/' || p[2] != '/')
        return NULL;

    /*
     * 返回 scheme 原文供提示语引用。scheme 长度上限为 32 个字符，
     * 用静态缓冲区保存即可；配置框是模态且单实例的，不存在重入。
     */
    {
        static char scheme[33];
        size_t n = (size_t)(p - host);
        if (n > sizeof(scheme) - 1)
            n = sizeof(scheme) - 1;
        memcpy(scheme, host, n);
        scheme[n] = '\0';
        return scheme;
    }
}

/*
 * 供 putty.c 的命令行启动路径复用：主机名带协议前缀时返回一条提示
 * 文案（malloc 所得，调用方负责 sfree），否则返回 NULL。
 */
char *cn_hostbox_scheme_complaint(Conf *conf)
{
    const char *scheme;

    if (conf_get_int(conf, CONF_protocol) == PROT_SERIAL)
        return NULL;

    scheme = hostbox_scheme_prefix(conf_get_str(conf, CONF_host));
    if (!scheme)
        return NULL;

    return dupprintf("主机名称格式错误，不能携带 https、http 等协议前缀。"
                     "\n\n"
                     "请去掉前缀后重新打开，例："
                     "\n\n"
                     "%s://example.com  改为  example.com",
                     scheme);
}

/*
 * Serial-port auto-fallback bookkeeping (H3). When
 * fill_serial_port_list() rewrites CONF_serline because the saved
 * port is absent, or because a physical lead displaced a Bluetooth
 * virtual one, we remember the value the user actually had saved and
 * whether the user has since picked a port by hand. Saving must keep
 * the user's value; only an explicit user choice may be persisted.
 *
 * The startup config dialog is modal and one per process, so these
 * file-scope statics live exactly as long as one config dialog use
 * (same lifetime argument as the M1/M2 serial_ui analysis); they are
 * reset at every dialog entry via serial_fallback_reset().
 */
static char *serial_fallback_original = NULL;
static bool serial_fallback_active = false;
static bool serial_user_picked = false;

void serial_fallback_reset(void)
{
    sfree(serial_fallback_original);
    serial_fallback_original = NULL;
    serial_fallback_active = false;
    serial_user_picked = false;
}

static void fill_serial_port_list(dlgcontrol *ctrl, dlgparam *dlg,
                                  Conf *conf, const char *current)
{
    char *saved = current ? dupstr(current) : NULL;
    if (saved)
        strip_port_suffix(saved);
    char **ports;
    int nports, i, selected = -1;
    bool present = false;

    dlg_update_start(ctrl, dlg);
    dlg_listbox_clear(ctrl, dlg);
    ports = get_serial_ports(&nports);
    for (i = 0; i < nports; i++) {
        char item[64];
        snprintf(item, sizeof(item), "%s（%s）", ports[i],
                 serial_port_is_bluetooth(ports[i]) ? "蓝牙" : "物理");
        dlg_listbox_add(ctrl, dlg, item);
        if (saved && !strcmp(saved, ports[i])) {
            present = true;
            selected = i;
        }
    }
    if (!present && nports > 0) {
        if (!serial_fallback_active) {
            /*
             * First auto-fallback in this dialog's lifetime: remember
             * the user's saved value so that saving keeps it instead
             * of baking in our substitution (H3).
             */
            serial_fallback_original = saved ? dupstr(saved) : dupstr("");
            serial_fallback_active = true;
        }
        sfree(saved);
        saved = dupstr(ports[0]);
        conf_set_str(conf, CONF_serline, saved);
        selected = 0;
    } else if (present && nports > 0 &&
               serial_port_is_bluetooth(saved)) {
        /*
         * The saved port is a Bluetooth virtual one. If a real serial
         * port is present (a USB console lead has been plugged in
         * since the setting was last used), prefer that instead of
         * staying on the Bluetooth entry.
         */
        for (i = 0; i < nports; i++) {
            if (!serial_port_is_bluetooth(ports[i])) {
                if (!serial_fallback_active) {
                    serial_fallback_original =
                        saved ? dupstr(saved) : dupstr("");
                    serial_fallback_active = true;
                }
                sfree(saved);
                saved = dupstr(ports[i]);
                conf_set_str(conf, CONF_serline, saved);
                selected = i;
                break;
            }
        }
    }
    free_serial_ports(ports, nports);
    /*
     * Highlight the port we're actually using, so that opening the
     * drop-down shows which entry is selected. This also puts the
     * text in the typing area, which is why it comes first.
     */
    if (selected >= 0)
        dlg_listbox_select(ctrl, dlg, selected);
    if (saved && saved[0]) {
        char display[96];
        if (serial_fallback_active && !serial_user_picked)
            snprintf(display, sizeof(display), "%s（%s，自动匹配）", saved,
                     serial_port_is_bluetooth(saved) ? "蓝牙" : "物理");
        else
            snprintf(display, sizeof(display), "%s（%s）", saved,
                     serial_port_is_bluetooth(saved) ? "蓝牙" : "物理");
        dlg_editbox_set(ctrl, dlg, display);
    } else {
        dlg_editbox_set(ctrl, dlg, "");
    }
    dlg_update_done(ctrl, dlg);
    sfree(saved);
}

static void cn_refresh_userbox(dlgparam *dlg);

/*
 * cn: 「记录日志」的意图槽位。定义提前到这里，因为 config_host_handler
 * 改目标时要按新主机名重算日志路径（见该函数 EVENT_VALCHANGE 分支）。
 * 原定义在下方 cn_take_log_request 附近，C 不允许在定义之前引用。
 */
static int cn_session_logtype_request;
static char *cn_session_logfile_request;

/*
 * cn: 「保存会话」的意图槽位。默认 true —— 主人要求默认勾选，
 * 与加这个复选框之前的行为完全一致。取消勾选后，本次连接或文件
 * 传输不写「已保存的会话」。它和日志开关一样是「一次性」意图：
 * 不进 Conf、不写注册表、不点亮保存按钮，每次打开配置框都回到默认。
 */
static bool cn_save_session_request = true;

static void config_host_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                void *data, int event)
{
    Conf *conf = (Conf *)data;

    /*
     * This function works just like the standard edit box handler,
     * only it has to choose the control's label and text from two
     * different places depending on the protocol.
     */
    if (event == EVENT_REFRESH) {
        bool serial = (conf_get_int(conf, CONF_protocol) == PROT_SERIAL);

        /*
         * In serial mode this control is a port picker, not a text
         * field, so forbid typing into it; the drop-down list is the
         * only way to choose a port. The same control doubles as the
         * host name box for the network protocols, where typing must
         * of course still work.
         */
        dlg_editbox_set_readonly(ctrl, dlg, serial);

        if (serial) {
            /*
             * This label text is carefully chosen to contain an n,
             * since that's the shortcut for the host name control.
             */
            dlg_label_change(ctrl, dlg, "串口(N)");
            fill_serial_port_list(ctrl, dlg, conf,
                                  conf_get_str(conf, CONF_serline));
        } else {
            /*
             * cn: 网络模式下不再灌历史条目，且必须清空列表——串口
             * 模式灌进来的端口条目若不清，切回 SSH 后列表非空，
             * 盖绘放行（箭头重现）且下拉弹出的还是 COM 残留。
             * 控件本体是 ctrl_combobox（has_list=true），列表操作
             * 合法；断言只在控件被换成无列表 editbox 时才会炸。
             */
            /*
             * cn: 标签必须同步恢复——串口分支把它改成了「串口(N)」，
             * 漏掉这行的话 SSH/Telnet 切回来标签就停在「串口」。
             */
            dlg_label_change(ctrl, dlg, HOST_BOX_TITLE);
            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            dlg_editbox_set(ctrl, dlg, conf_get_str(conf, CONF_host));
            dlg_update_done(ctrl, dlg);
        }
    } else if (event == EVENT_VALCHANGE) {
        char *s = dlg_editbox_get(ctrl, dlg);
        if (conf_get_int(conf, CONF_protocol) == PROT_SERIAL) {
            /*
             * Picking an entry from the drop-down puts its display text
             * ("COM4（蓝牙）") into the edit box. Store the bare port
             * name; the box keeps showing the annotated form.
             */
            strip_port_suffix(s);
            conf_set_str(conf, CONF_serline, s);
            serial_user_picked = true;
            serial_fallback_active = false; /* the user's choice wins */
        } else {
            conf_set_str(conf, CONF_host, s);
            /*
             * cn: 用户习惯把用户名写在主机名里（root@1.2.3.4）。那样
             * SSH 层得自己拆，主机名框看着也别扭。这里当场把 @ 前面那
             * 段提到「用户名」框，主机名只留地址本身 —— 四项内容各归
             * 各位，后面「填齐四项就直连」的判断才有一致的依据。
             */
            char *at = strrchr(s, '@');
            if (at && at != s && at[1]) {
                char *user = dupstr(s);
                user[at - s] = '\0';
                conf_set_str(conf, CONF_username, user);
                sfree(user);
                char *hostonly = dupstr(at + 1);
                conf_set_str(conf, CONF_host, hostonly);
                dlg_editbox_set(ctrl, dlg, hostonly);
                sfree(hostonly);
                /*
                 * 用户名框是另一个控件，得让它重新读一次值。只刷这
                 * 一个控件 —— dlg_refresh(NULL, dlg) 会把全对话框的
                 * 控制都刷一遍，连带触发历史列表重建，没必要。
                 */
                cn_refresh_userbox(dlg);
            }
        }
        sfree(s);
        /* cn: 主机名变了，会话页按钮的可用状态要跟着重算。 */
        cn_session_buttons_changed(dlg, conf);

        /*
         * cn: 改主机名/串口后，若「记录日志」已勾选，必须按新目标重算
         * 日志文件名（2026-11-19）。一次性日志的文件名是「点勾选时」
         * 按当时的目标定死的（见 cn_log_path_for_runtime）；典型翻车
         * 场景：选中历史会话 10.0.0.1（路径定成 10.0.0.1）→ 把主机名
         * 改成 10.0.0.3 → 连接，日志仍落在 10.0.0.1_*.log。这里在目标
         * 变更时重算，路径始终对应最终连接目标。未勾选（意图为 0）时
         * 不动，避免用户还没决定记录就凭空生成路径。串口模式同样走这个
         * 分支，conf_dest 会取 serline，一并覆盖。
         */
        if (cn_session_logtype_request != 0) {
            sfree(cn_session_logfile_request);
            cn_session_logfile_request = cn_log_path_for_runtime(conf);
        }

        /* cn: 用户改了主机名 —— 以当前框内容过滤会话历史。 */
        cn_filter_history_from_host(dlg, conf);
    }
}

/*
 * cn: 波特率下拉框的预设值（2026-11-09 主人定：只保留三个常用档 + 自定义）。
 *
 * 串口模式下，会话页的「串口配置」列表还提供完整的波特率档位（从 1200
 * 到 921600）。顶部这个下拉框只列网络设备控制台真正会遇到的三个档位：
 * 9600（华为/华三/思科等绝大多数）、19200（工业设备）、115200
 * （MikroTik/Ubiquiti/服务器 BMC）。其余值靠「自定义」或列表里选。
 */
static const int cn_serial_speed_presets[] = { 9600, 19200, 115200 };
#define NCN_SERIAL_SPEED_PRESETS ((int)lenof(cn_serial_speed_presets))

static void config_port_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                void *data, int event)
{
    Conf *conf = (Conf *)data;
    char buf[80];

    /*
     * This function works similarly to the standard edit box handler,
     * only it has to choose the control's label and text from two
     * different places depending on the protocol.
     *
     * cn: 这个控件是 combo box（可输入的下拉框），两种协议共用：
     *   - 网络模式：端口号，可手输（波特率列表清空、不显示箭头）；
     *   - 串口模式：波特率，下拉给三个常用档，也可手填任意值。
     */
    if (event == EVENT_REFRESH) {
        bool serial = (conf_get_int(conf, CONF_protocol) == PROT_SERIAL);

        /* cn: 网络端口最多五位（65535），串口波特率最多六位（115200）。
         * 切协议时同步改输入的位数上限；数字过滤在 Windows 层按此生效。 */
        dlg_editbox_set_digit_limit(ctrl, dlg, serial ? 6 : 5);

        if (serial) {
            /*
             * This label text is carefully chosen to contain a p,
             * since that's the shortcut for the port control.
             */
            dlg_label_change(ctrl, dlg, "波特率(P)");
            sprintf(buf, "%d", conf_get_int(conf, CONF_serspeed));

            /*
             * 灌入预设档位。与主机名框同一套做法：列表只在串口模式
             * 下非空，网络模式必须清空 —— 残留的波特率条目会让端口框
             * 冒出下拉箭头，点开还是波特率数字，看着像串口没退干净。
             */
            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            for (int i = 0; i < NCN_SERIAL_SPEED_PRESETS; i++) {
                char num[16];
                sprintf(num, "%d", cn_serial_speed_presets[i]);
                dlg_listbox_add(ctrl, dlg, num);
            }
            dlg_listbox_add(ctrl, dlg, "自定义");
            dlg_update_done(ctrl, dlg);
        } else {
            dlg_label_change(ctrl, dlg, PORT_BOX_TITLE);
            if (conf_get_int(conf, CONF_port) != 0)
                sprintf(buf, "%d", conf_get_int(conf, CONF_port));
            else
                /* Display an (invalid) port of 0 as blank */
                buf[0] = '\0';

            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            dlg_update_done(ctrl, dlg);
        }
        dlg_editbox_set(ctrl, dlg, buf);
    } else if (event == EVENT_VALCHANGE) {
        char *s = dlg_editbox_get(ctrl, dlg);
        int i;

        /*
         * cn: 选中「自定义」不是要写入 0 —— 它只是让用户能接着手填。
         * combo box 是 CBS_DROPDOWN，选中项的文字会被填进编辑区，
         * 所以这里遇到非数字就当作「用户还要继续输入」，什么都不写，
         * 也不回写框内容（回写会把刚清空的框又塞回旧值）。
         */
        if (!s || !*s || strcmp(s, "自定义") == 0) {
            sfree(s);
            return;
        }
        for (const char *q = s; *q; q++) {
            if (*q < '0' || *q > '9') {
                sfree(s);
                return;
            }
        }
        i = atoi(s);
        sfree(s);

        if (conf_get_int(conf, CONF_protocol) == PROT_SERIAL)
            conf_set_int(conf, CONF_serspeed, i);
        else
            conf_set_int(conf, CONF_port, i);

        /* cn: 端口变了，会话页按钮的可用状态要跟着重算。 */
        cn_session_buttons_changed(dlg, conf);
        /* cn: 用户改了端口 —— 以当前主机名框内容过滤会话历史。 */
        cn_filter_history_from_host(dlg, conf);
    }
}

struct sessionsaver_data;       /* 定义见下方的会话页按钮集合 */

/*
 * cn: 「用户名」输入框。
 *
 * 直接读写 CONF_username —— 它就是 SSH 会拿去当登录名的那一项，所以
 * 在会话页填了用户名，SSH 握手时就不会再问 "login as:"。用 ambi 版本
 * 读写保持与 conf_editbox_handler 的 STR_AMBI 语义一致（UTF-8 与本地
 * 编码都认），避免在这个控件上踩 conf_get_str 的断言。
 */
static void config_user_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                void *data, int event)
{
    Conf *conf = (Conf *)data;

    if (event == EVENT_REFRESH) {
        bool utf8;
        char *field = conf_get_str_ambi(conf, CONF_username, &utf8);
        if (utf8)
            dlg_editbox_set_utf8(ctrl, dlg, field);
        else
            dlg_editbox_set(ctrl, dlg, field);
    } else if (event == EVENT_VALCHANGE) {
        char *field = dlg_editbox_get_utf8(ctrl, dlg);
        if (!conf_try_set_utf8(conf, CONF_username, field)) {
            sfree(field);
            field = dlg_editbox_get(ctrl, dlg);
            conf_set_str(conf, CONF_username, field);
        }
        sfree(field);
        /* cn: 用户名填了，按钮的可用状态要重算。 */
        cn_session_buttons_changed(dlg, conf);
        /* cn: 用户改了用户名 —— 以当前主机名框内容过滤会话历史。 */
        cn_filter_history_from_host(dlg, conf);
    }
}

/*
 * cn: 「凭据（密码）」输入框。
 *
 * 密码不进 Conf —— 主人明确选了「不落盘、只在本次连接生效」。它被
 * 暂存在 cmdline.c 的自动应答槽位里（cmdline_set_password），SSH 层
 * 遇到密码提示时会直接取用，不再弹输入框。
 *
 * 控件本身是掩码输入框（dialog.h 的 editbox.password），值用明文取回
 * 来即可，显示由系统负责。
 */
/*
 * cn: 「凭据（密码）」输入框正在被程序回填的标记。
 *
 * 回填后系统会发 EN_CHANGE，handler 会以 EVENT_VALCHANGE 收到一次，
 * 此时框里是「我们要它显示的值」而不是用户输入。若不拦住，回填空串
 * 就会把刚存进 cmdline 的密码当成「用户清空了框」抹掉。
 */
static bool cn_passbox_refilling;

/*
 * cn: 用户是否主动把密码框清空过。
 *
 * cmdline 槽位只有「有密码」和「没有」两种状态，分不出「用户清空了」
 * 和「本次没填」。而写历史时这两者必须区别对待：前者要真把记录里的
 * 密码删掉，后者得保留原值，否则用户从命令行启动一次 PuTTY，所有
 * 会话记着的密码就全没了。
 */
static bool cn_password_cleared_by_user;

/*
 * cn: 写历史时该给这条会话配什么密码。
 *
 * NULL 表示「不知道，保留原值」；空串表示「用户清空了，删掉记录」。
 */
static const char *cn_password_for_history(void)
{
    const char *pw = cmdline_get_password();
    if (!pw && cn_password_cleared_by_user)
        return "";
    return pw;
}

static void config_pass_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                void *data, int event)
{
    if (event == EVENT_REFRESH) {
        /*
         * 密码不持久化，刷新时把框清空 —— 打开配置框、切换面板回来，
         * 都不该把上一次的口令重新显示出来。
         */
        cn_passbox_refilling = true;
        dlg_editbox_set(ctrl, dlg, "");
        cn_passbox_refilling = false;
        cn_trace("PASSH refresh refilling=%d", (int)cn_passbox_refilling);
    } else if (event == EVENT_VALCHANGE) {
        if (cn_passbox_refilling)
            return;             /* 程序回填引起的，不是用户编辑 */
        char *s = dlg_editbox_get(ctrl, dlg);
        cn_trace("PASSH valchange len=%d refilling=%d", (int)strlen(s),
                 (int)cn_passbox_refilling);
        cmdline_set_password(s);
        cn_password_cleared_by_user = !s[0];
        smemclr(s, strlen(s));
        sfree(s);
        cn_session_buttons_changed(dlg, (Conf *)data);
        /* cn: 用户改了凭据 —— 以当前主机名框内容过滤会话历史。 */
        cn_filter_history_from_host(dlg, (Conf *)data);
    }
}

struct hostport {
    dlgcontrol *host, *port, *protradio;
    bool mid_refresh;
    /*
     * cn: 反向指到会话页的按钮集合，让协议切换能即时更新「载入
     * 密钥」的显隐与「连接」的可用状态。sessionsaver_data 先于
     * 本结构建立，指针始终有效。
     */
    struct sessionsaver_data *ssd;
};

/*
 * cn: 会话页两个按钮的外观依赖主机名 / 端口 / 协议，而这三个
 * 设置在任意输入框变化时都可能变。hostport 与 sessionsaver_data
 * 都是 config box 打开时一次性分配的，用文件级指针把「当前会话页」
 * 记下来，供这些 handler 在变化后触发一次按钮状态重算。
 * 配置框是模态且进程内单实例，不需要考虑并发。
 */
static struct sessionsaver_data *cn_session_ssd;

/*
 * cn: 会话历史自动回填期间为 true。
 * 回填是程序行为，不该激活搜索过滤；四个输入框 handler 用它挡掉联动。
 * 用户名/凭据是纯 Edit，WM_SETTEXT 回填也会发 EN_CHANGE，没有这道闸门
 * 就会误判成"用户改了"而触发筛选。
 */
static bool cn_history_refilling;

/*
 * cn: 由当前主机名输入框内容更新过滤词并刷新会话历史。
 * 四个输入框（主机/端口/用户名/凭据）由用户改动后都调它 —— 过滤词
 * 始终是主机名框里那一刻显示的值。
 */
static void cn_filter_history_from_host(dlgparam *dlg, Conf *conf);

static bool session_page_inputs_filled(Conf *conf);
static void set_button_muted(dlgparam *dlg, dlgcontrol *ctrl, bool muted);
static void refresh_session_buttons(struct sessionsaver_data *ssd,
                                    dlgparam *dlg, Conf *conf);
static void cn_reset_session_inputs(struct sessionsaver_data *ssd,
                                    dlgparam *dlg, Conf *conf, int newproto);

/* cn: 未填齐时点按钮的统一提示。 */
#define CN_INPUT_INCOMPLETE_MSG \
    "请先输入主机名称（IP 地址）和端口号"

/*
 * cn: 只刷新「用户名」框。
 *
 * 主机名框里拆出 user@host 之后，用户名框需要重新读一次 Conf。用
 * dlg_refresh(NULL, dlg) 会把全对话框刷一遍（含历史列表重建），代价
 * 与收益不成比例，所以单独交给这个控件自己的 handler 走一次
 * EVENT_REFRESH。
 *
 * 实现放在 sessionsaver_data 完整定义之后，这里先留声明。
 */

static void cn_session_buttons_changed(dlgparam *dlg, Conf *conf)
{
    if (cn_session_ssd)
        refresh_session_buttons(cn_session_ssd, dlg, conf);
}

/*
 * cn: 「载入密钥」跳转到证书页后，希望光标直接落在私钥文件框里。
 *
 * 切页会销毁并重建面板控件，跳转那一刻目标控件还不存在，所以只能
 * 先记个意图，等证书页的私钥框收到 EVENT_REFRESH（即它刚被创建、
 * 值也填好）时再把焦点交过去。
 */
static bool cn_focus_keyfile_on_refresh;

/*
 * cn: 用户在配置框里点了「文件传输」，希望关掉配置框后直接开传输窗口。
 *
 * 配置框的返回值只有「连接 / 取消」两态（do_config 返回 bool），多塞
 * 一个返回值要动一路平台接口。这里用一个标志把意图带出去：点按钮时
 * 置位并结束对话框，调用方在 do_config 之后检查它。
 */
static bool cn_session_wants_xfer;

bool cn_take_xfer_request(void)
{
    bool ret = cn_session_wants_xfer;
    cn_session_wants_xfer = false;
    return ret;
}

/*
 * cn: 「连接 / 文件传输」操作期间，按钮变成「停止」并支持主动中断。
 *
 * 状态机（2026-12-04 主人要求）：
 *
 *   CN_OP_NONE  —— 空闲。按钮显示「连接」「文件传输」。
 *   操作开始    —— 进入 CN_OP_CONNECT 或 CN_OP_XFER，占住 cn_busy，
 *                  并把对应按钮文案改成「停止」。
 *   操作期间    —— 再点那两个按钮中的任一个（它们这时都叫「停止」）
 *                  就是请求中断：置 cn_op_stop_requested。
 *   操作结束    —— 无论成功、失败还是被中断，都回到 NONE、恢复文案。
 *
 * 为什么按钮要改成「停止」而不是另加一个按钮：主人明确要求「点击后原本
 * 的文案变更为停止」，且不需要二次确认。
 *
 * 中断是协作式的：探测/等待循环每一轮检查 cn_op_stop_requested，
 * 看到就提前收尾。不做强杀 —— 这两条链路正持有着 socket 与后端状态，
 * 硬断会留下半死连接。
 */
enum { CN_OP_NONE = 0, CN_OP_CONNECT, CN_OP_XFER };

static int cn_op_kind = CN_OP_NONE;
static bool cn_op_stop_requested = false;

/* 这两个按钮在操作期间的文案与恢复文案。 */
#define CN_OP_TEXT_CONNECT   "连接(O)"
#define CN_OP_TEXT_XFER      "文件传输(F)"
#define CN_OP_TEXT_STOP      "停止(S)"

/*
 * 把某个按钮的文案设成 text。用 dlg_label_change：它会按控件的快捷
 * 键设置做转义，直接 dlg_text_set 只认 CTRL_TEXT，对按钮是断言失败。
 */
static void cn_set_button_label(dlgparam *dlg, dlgcontrol *ctrl,
                                const char *text)
{
    if (ctrl)
        dlg_label_change(ctrl, dlg, text);
}

/* 给按钮上 / 下「停止态」红字。 */
static void cn_set_button_stopping(dlgparam *dlg, dlgcontrol *ctrl,
                                   bool stopping)
{
    int id;

    if (!ctrl)
        return;
    id = dlg_get_ctrl_base_id(dlg, ctrl);
    if (id < 0)
        return;
    dlg_set_button_stopping(dlg, id, stopping);
}

/*
 * cn: 用户在会话页点了「记录日志」。
 *
 * 需求是「一次性生效」：只在本次连接记，绝不写注册表、也不让保存按钮
 * 变脏。所以这里跟「文件传输」用同一套意图标志的办法 —— 点按钮时置位
 * 并结束对话框，窗口启动流程在 log_init 之前把它注入到窗口自己那份
 * Conf 副本里（log_init 内部还会再 conf_copy 一次，用户配置始终没被碰）。
 *
 * 值存的是要记的日志类型（LGTYP_ASCII 等），0 表示没这个意图。
 * （变量定义已提前到 config_host_handler 之前，见文件上方。）
 */
int cn_take_log_request(char **path_out)
{
    int ret = cn_session_logtype_request;
    if (path_out)
        *path_out = cn_session_logfile_request;
    else
        sfree(cn_session_logfile_request);
    cn_session_logtype_request = 0;
    cn_session_logfile_request = NULL;
    return ret;
}

/*
 * cn: 把「记录日志」的意图落到 Conf 上。
 *
 * 调用点必须在窗口自己那份 Conf 副本上、且在 log_init 之前：log_init
 * 会再 conf_copy 一次，logtype/logfilename 都从这份副本读，所以用户
 * 的注册表配置始终没被碰过，下一次打开程序自然回到「不记录」。
 *
 * 覆盖策略固定为「追加」：文件名里已带秒级时间戳，正常情况下不会重名；
 * 万一同一秒内重复点击，追加比静默覆盖安全 —— 不丢数据。
 */
void cn_apply_log_request(Conf *conf)
{
    char *path = NULL;
    int logtype = cn_take_log_request(&path);

    if (logtype) {
        conf_set_int(conf, CONF_logtype, logtype);
        conf_set_int(conf, CONF_logxfovr, LGXF_APN);
        if (path) {
            Filename *fn = filename_from_str(path);
            conf_set_filename(conf, CONF_logfilename, fn);
            filename_free(fn);
        }
    }
    sfree(path);
}

/*
 * cn: 丢掉尚未消费的「记录日志」意图。
 *
 * 开关按钮不再结束配置框，所以意图可能在配置框里被点开之后，用户又
 * 点了「取消」/直接关窗 —— 那次连接根本没发生。若不清理，下一次打开
 * 配置框时按钮显示「记录日志」，静态槽位里却还留着上一轮的路径，
 * 两者对不上，用户点了连接就会莫名其妙开始记录。
 *
 * 在 do_config 入口调用：每次进配置框都是全新一轮，上一轮的开关状态
 * 一律作废。已连接的会话不受影响 —— 那边的日志早已注入窗口自己的
 * Conf 副本，与这个槽位无关。
 */
void cn_reset_log_request(void)
{
    sfree(cn_session_logfile_request);
    cn_session_logfile_request = NULL;
    cn_session_logtype_request = 0;
}

/*
 * cn: 「保存会话」意图复位。do_config 入口调用，保证每次打开配置框
 * 都回到默认勾选（true）——否则上一轮取消勾选后关窗，下一轮打开仍
 * 停在未勾选，与「默认勾起」的要求相悖。
 */
void cn_reset_save_session_request(void)
{
    cn_save_session_request = true;
}

/*
 * cn: 按历史条目里记的开关状态，把「记录日志」意图置位或清掉。
 *
 * 回填走的仍是静态槽位，不碰 Conf 的 logtype —— 用户配置保持干净，
 * 下次开程序默认还是不记录。这与「协议」那种回填不同：协议是连接
 * 目标的一部分，必须写进 Conf；日志是「这一轮要不要记」的意愿，
 * 位置本来就该在槽位里。
 *
 * 路径必须在这里重新算：槽位里的旧路径是上一条会话的（可能还是别的
 * 主机名），照搬会把日志记到错误的名字下。enable 为真时按当前 Conf
 * 里的目标现算一份。
 */
static void cn_set_log_request_from_history(Conf *conf, bool enable)
{
    sfree(cn_session_logfile_request);
    cn_session_logfile_request = NULL;
    cn_session_logtype_request = 0;

    if (enable) {
        cn_session_logfile_request = cn_log_path_for_runtime(conf);
        cn_session_logtype_request = LGTYP_ASCII;
    }
}

/*
 * cn: 生成「一次性日志」的完整路径：程序目录\主机名_年月日_时分秒.log
 *
 * 文件名里不拼 &H 占位符而是直接写死主机名，是因为占位符由 logging.c
 * 在打开文件那一刻才展开，而这里需要在点击时就把路径确定下来（按钮上
 * 要显示、日志页也要能看见）。主机名可能含 IPv6 冒号等非法字符，用
 * filename_char_sanitise 逐个消毒。
 *
 * 拿不到 exe 路径时退回相对路径，行为与上游默认值一致。
 */
char *cn_log_path_for_runtime(Conf *conf)
{
    char fname[512];
    char stamp[64];
    struct tm tm = ltime();
    const char *dest = conf_dest(conf);
    size_t n = 0;

    if (!dest || !*dest)
        dest = "session";
    /* 主机名/串口名逐个消毒：IPv6 地址里的冒号在 Windows 文件名中非法。 */
    for (const char *p = dest; *p && n < sizeof(fname) - 32; p++)
        fname[n++] = filename_char_sanitise(*p);
    fname[n++] = '_';

    strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tm);
    for (const char *p = stamp; *p && n < sizeof(fname) - 8; p++)
        fname[n++] = *p;
    strcpy(fname + n, ".log");

    /*
     * 落到用户桌面（2026-11-09 主人指定）：日志是给人看的产物，桌面
     * 最顺手，不用去程序目录翻。
     *
     * 取法照搬 storage.c 的既有套路：动态加载 shell32 的
     * SHGetFolderPathA，走 CSIDL_DESKTOPDIRECTORY。动态加载而不是直接
     * 链接，是因为仓库一直避免对 shell32 建静态依赖（老系统上未必有）。
     *
     * 拿不到桌面路径时退回程序目录 —— 不能退回 cwd：从快捷方式启动
     * 时 cwd 可能是系统目录，日志会散落到用户找不到的地方。
     */
    {
        static HMODULE shell32_module = NULL;
        static HRESULT (WINAPI *p_SHGetFolderPathA)(
            HWND, int, HANDLE, DWORD, LPSTR) = NULL;
        static bool tried_desktop = false;

        if (!tried_desktop) {
            shell32_module = load_system32_dll("shell32.dll");
            if (shell32_module) {
                p_SHGetFolderPathA = (HRESULT (WINAPI *)(HWND, int, HANDLE,
                                                         DWORD, LPSTR))
                    GetProcAddress(shell32_module, "SHGetFolderPathA");
            }
            tried_desktop = true;
        }
        if (p_SHGetFolderPathA) {
            char desk[MAX_PATH + 1];
            if (SUCCEEDED(p_SHGetFolderPathA(NULL, CSIDL_DESKTOPDIRECTORY,
                                             NULL, SHGFP_TYPE_CURRENT, desk))) {
                char *out = dupprintf("%s\\%s", desk, fname);
                return out;
            }
        }
    }
    {
        wchar_t exedir[MAX_PATH];
        if (GetModuleFileNameW(NULL, exedir, MAX_PATH) != 0) {
            wchar_t *slash = wcsrchr(exedir, L'\\');
            if (slash) {
                char *dir, *out;
                *slash = L'\0';
                dir = dup_wc_to_mb(CP_UTF8, exedir, "?");
                out = dupprintf("%s\\%s", dir, fname);
                sfree(dir);
                return out;
            }
        }
    }
    return dupstr(fname);
}

/*
 * cn: 「记录日志」复选框的 handler（2026-11-09 由按钮改版）。
 *
 * 与 conf_checkbox_handler 的根本区别：勾选结果不进 Conf，只写进静态
 * 意图槽位。Conf 一旦被写就会点亮「保存」按钮、并可能被落盘，而这条
 * 开关的语义是「只对本次连接生效」，落盘就变成永久设置了。
 *
 * 两个事件：
 *   - EVENT_VALCHANGE：用户勾/取消。勾选时校验目标是否填齐（日志文件名
 *     要从主机名生成），不齐则弹提示并把勾去掉，回到未勾选态。
 *   - EVENT_REFRESH：切页会销毁重建面板控件，新控件默认未勾选。这里按
 *     意图槽位把勾选态重新施加一遍，否则开关看着是关的、实际还开着。
 *
 * 取消勾选不做目标校验：已经开着的开关必须能关掉，哪怕用户把主机名
 * 清空了也得能关。
 */
static void cn_session_logcheckbox_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                           void *data, int event)
{
    Conf *conf = (Conf *)data;

    if (event == EVENT_VALCHANGE) {
        if (dlg_checkbox_get(ctrl, dlg)) {
            if (!session_page_inputs_filled(conf)) {
                dlg_info_msg(dlg, CN_INPUT_INCOMPLETE_MSG);
                /* 退回未勾选：意图没建立起来，勾选态就不该留着。 */
                dlg_checkbox_set(ctrl, dlg, false);
                return;
            }
            sfree(cn_session_logfile_request);
            cn_session_logfile_request = cn_log_path_for_runtime(conf);
            cn_session_logtype_request = LGTYP_ASCII;
        } else {
            sfree(cn_session_logfile_request);
            cn_session_logfile_request = NULL;
            cn_session_logtype_request = 0;
        }
        /*
         * 勾选态落定后把焦点交还给分类树。复选框带着焦点时，系统会在
         * 文字周围画一圈虚线焦点框，看着像「文字被选中」；切页时上游
         * 本来就把焦点给了树，虚线随之消失 —— 这里复用同一落点，让
         * 勾选后的观感与切页一致，勾选状态本身不受影响。
         */
        if (dlg->focus_treeview)
            dlg->focus_treeview(dlg);
    } else if (event == EVENT_REFRESH) {
        dlg_checkbox_set(ctrl, dlg, cn_session_logtype_request != 0);
    }
}

/*
 * cn: 「保存会话」复选框。与日志框同款的一次性开关：只改意图槽位，
 * 不碰 Conf，因此不进改动清单、不触发保存按钮。默认勾选由槽位初值
 * （true）决定；切页重建控件时按槽位恢复勾选态。
 * 勾选态落定后把焦点交还分类树，避免虚线焦点框的观感问题（同日志框）。
 */
static void cn_session_savecheckbox_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                            void *data, int event)
{
    (void)data;                 /* 开关不读写 Conf */

    if (event == EVENT_VALCHANGE)
        cn_save_session_request = dlg_checkbox_get(ctrl, dlg);
    else if (event == EVENT_REFRESH)
        dlg_checkbox_set(ctrl, dlg, cn_save_session_request);
    if (event == EVENT_VALCHANGE && dlg->focus_treeview)
        dlg->focus_treeview(dlg);
}

/*
 * 私钥文件框专用 handler：平时完全等同 conf_filesel_handler，只在
 * 被「载入密钥」点名时额外抢一次焦点。
 */
static void cn_keyfile_handler(dlgcontrol *ctrl, dlgparam *dlg,
                               void *data, int event)
{
    conf_filesel_handler(ctrl, dlg, data, event);

    /*
     * 私钥是「文件传输」门控的凭据之一，但它在证书页改，会话页的
     * 按钮听不到变化 —— 不补这次刷新，选完密钥回来按钮还画成灰的
     * （判定早改对了，纯显示问题）。REFRESH 也刷，覆盖自动转换
     * 回填的路径。
     */
    if (event == EVENT_VALCHANGE || event == EVENT_REFRESH)
        cn_session_buttons_changed(dlg, (Conf *)data);

    if (event == EVENT_REFRESH && cn_focus_keyfile_on_refresh) {
        cn_focus_keyfile_on_refresh = false;
        dlg_set_focus(ctrl, dlg);
    }
}

/*
 * The "Other:" list holds the protocols that did not earn a radio
 * button. It only governs the connection when "Other:" is the chosen
 * type, so that is when it is drawn at full strength; otherwise it is
 * muted, to match the radio button beside it.
 *
 * Whether the current protocol is one of the radio buttons is asked of
 * the button group itself rather than hardcoded, since which protocols
 * get a button depends on which backends were compiled in.
 */
/*
 * Shared handler for protocol radio-button and drop-list controls.
 * Handles the interaction of those two controls, and also changes
 * the setting of the port box to match the protocol if necessary,
 * and refreshes both host and port boxes when switching to/from the
 * serial backend.
 */
static void config_protocols_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                     void *data, int event)
{
    Conf *conf = (Conf *)data;
    int curproto = conf_get_int(conf, CONF_protocol);
    struct hostport *hp = (struct hostport *)ctrl->context.p;

    if (event == EVENT_REFRESH) {
        /*
         * Refresh the states of the controls from Conf.
         *
         * When refreshing these controls, we have to watch out for
         * re-entrancy: because there are two controls involved, the
         * refresh is not atomic, so the VALCHANGE and/or SELCHANGE
         * callbacks resulting from our updates here might cause other
         * settings here to change unwantedly. (E.g. setting the list
         * selection shouldn't trigger the SELCHANGE side effect of
         * selecting the Other radio button; setting the radio button
         * to Other here shouldn't have the side effect of selecting
         * whatever protocol is _currently_ selected in the list box,
         * if we haven't selected the right one yet.)
         */
        hp->mid_refresh = true;

        if (ctrl == hp->protradio) {
            /* Available buttons were set up when control was created.
             * Just select one of them, possibly. */
            int hit = -1;
            for (int button = 0; button < ctrl->radio.nbuttons; button++)
                if (curproto == ctrl->radio.buttondata[button].i) {
                    hit = button;
                    break;
                }
            if (hit < 0) {
                /*
                 * The saved protocol no longer exists (e.g. sessions
                 * saved when Rlogin or SUPDUP were still offered).
                 * Fall back to SSH, and make the Conf agree so the
                 * port box follows.
                 */
                hit = 0;
                conf_set_int(conf, CONF_protocol, PROT_SSH);
            }
            dlg_radiobutton_set(ctrl, dlg, hit);
        }

        hp->mid_refresh = false;
    } else if (!hp->mid_refresh) {
        /*
         * Potentially update Conf from the states of the controls.
         */
        int newproto = curproto;

        if (event == EVENT_VALCHANGE && ctrl == hp->protradio) {
            int button = dlg_radiobutton_get(ctrl, dlg);
            assert(button >= 0 && button < ctrl->radio.nbuttons);
            newproto = ctrl->radio.buttondata[button].i;
        }

        if (newproto != curproto) {
            conf_set_int(conf, CONF_protocol, newproto);

            /*
             * cn: 换连接类型后不再把上一类型的表单内容带过去 ——
             * 主机名/端口/用户名/凭据一律恢复默认值，历史列表的
             * 选中也一并取消（2026-12-05 主人要求）。
             */
            cn_reset_session_inputs(hp->ssd, dlg, conf, newproto);
        }
    }
}

static void loggingbuttons_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                   void *data, int event)
{
    int button;
    Conf *conf = (Conf *)data;
    /* This function works just like the standard radio-button handler,
     * but it has to fall back to "不记录日志" in situations where the
     * configured logging type isn't applicable.
     */
    if (event == EVENT_REFRESH) {
        int logtype = conf_get_int(conf, CONF_logtype);

        for (button = 0; button < ctrl->radio.nbuttons; button++)
            if (logtype == ctrl->radio.buttondata[button].i)
                break;

        /* We fell off the end, so we lack the configured logging type */
        if (button == ctrl->radio.nbuttons) {
            button = 0;
            conf_set_int(conf, CONF_logtype, LGTYP_NONE);
        }
        dlg_radiobutton_set(ctrl, dlg, button);
    } else if (event == EVENT_VALCHANGE) {
        button = dlg_radiobutton_get(ctrl, dlg);
        assert(button >= 0 && button < ctrl->radio.nbuttons);
        conf_set_int(conf, CONF_logtype, ctrl->radio.buttondata[button].i);
    }
}

static void numeric_keypad_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                   void *data, int event)
{
    int button;
    Conf *conf = (Conf *)data;
    /*
     * This function works much like the standard radio button
     * handler, but it has to handle two fields in Conf.
     */
    if (event == EVENT_REFRESH) {
        if (conf_get_bool(conf, CONF_nethack_keypad))
            button = 2;
        else if (conf_get_bool(conf, CONF_app_keypad))
            button = 1;
        else
            button = 0;
        assert(button < ctrl->radio.nbuttons);
        dlg_radiobutton_set(ctrl, dlg, button);
    } else if (event == EVENT_VALCHANGE) {
        button = dlg_radiobutton_get(ctrl, dlg);
        assert(button >= 0 && button < ctrl->radio.nbuttons);
        if (button == 2) {
            conf_set_bool(conf, CONF_app_keypad, false);
            conf_set_bool(conf, CONF_nethack_keypad, true);
        } else {
            conf_set_bool(conf, CONF_app_keypad, (button != 0));
            conf_set_bool(conf, CONF_nethack_keypad, false);
        }
    }
}

static void cipherlist_handler(dlgcontrol *ctrl, dlgparam *dlg,
                               void *data, int event)
{
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        int i;

        static const struct { const char *s; int c; } ciphers[] = {
            { "ChaCha20 (仅限 SSH-2)",  CIPHER_CHACHA20 },
            { "AES-GCM (仅限 SSH-2)",   CIPHER_AESGCM },
            { "3DES",                   CIPHER_3DES },
            { "Blowfish",               CIPHER_BLOWFISH },
            { "DES",                    CIPHER_DES },
            { "AES (仅限 SSH-2)",       CIPHER_AES },
            { "Arcfour (仅限 SSH-2)",   CIPHER_ARCFOUR },
            { "-- 下面为警告选项 --",  CIPHER_WARN }
        };

        /* Set up the "已选加密算法" box. */
        /* (cipherlist assumed to contain all ciphers) */
        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);
        for (i = 0; i < CIPHER_MAX; i++) {
            int c = conf_get_int_int(conf, CONF_ssh_cipherlist, i);
            int j;
            const char *cstr = NULL;
            for (j = 0; j < (sizeof ciphers) / (sizeof ciphers[0]); j++) {
                if (ciphers[j].c == c) {
                    cstr = ciphers[j].s;
                    break;
                }
            }
            dlg_listbox_addwithid(ctrl, dlg, cstr, c);
        }
        dlg_update_done(ctrl, dlg);

    } else if (event == EVENT_VALCHANGE) {
        int i;

        /* Update array to match the list box. */
        for (i=0; i < CIPHER_MAX; i++)
            conf_set_int_int(conf, CONF_ssh_cipherlist, i,
                             dlg_listbox_getid(ctrl, dlg, i));
    }
}

#ifndef NO_GSSAPI
static void gsslist_handler(dlgcontrol *ctrl, dlgparam *dlg,
                            void *data, int event)
{
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        int i;

        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);
        for (i = 0; i < ngsslibs; i++) {
            int id = conf_get_int_int(conf, CONF_ssh_gsslist, i);
            assert(id >= 0 && id < ngsslibs);
            dlg_listbox_addwithid(ctrl, dlg, gsslibnames[id], id);
        }
        dlg_update_done(ctrl, dlg);

    } else if (event == EVENT_VALCHANGE) {
        int i;

        /* Update array to match the list box. */
        for (i=0; i < ngsslibs; i++)
            conf_set_int_int(conf, CONF_ssh_gsslist, i,
                             dlg_listbox_getid(ctrl, dlg, i));
    }
}
#endif

static void kexlist_handler(dlgcontrol *ctrl, dlgparam *dlg,
                            void *data, int event)
{
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        int i;

        static const struct { const char *s; int k; } kexes[] = {
            { "Diffie-Hellman group 1 (1024-bit)",  KEX_DHGROUP1 },
            { "Diffie-Hellman group 14 (2048-bit)", KEX_DHGROUP14 },
            { "Diffie-Hellman group 15 (3072-bit)", KEX_DHGROUP15 },
            { "Diffie-Hellman group 16 (4096-bit)", KEX_DHGROUP16 },
            { "Diffie-Hellman group 17 (6144-bit)", KEX_DHGROUP17 },
            { "Diffie-Hellman group 18 (8192-bit)", KEX_DHGROUP18 },
            { "Diffie-Hellman 组交换",      KEX_DHGEX },
            { "基于 RSA 的密钥交换",             KEX_RSA },
            { "ECDH 密钥交换",                  KEX_ECDH },
            { "NTRU Prime / Curve25519 hybrid kex", KEX_NTRU_HYBRID },
            { "ML-KEM / Curve25519 hybrid kex",     KEX_MLKEM_25519_HYBRID },
            { "ML-KEM / NIST ECDH hybrid kex",      KEX_MLKEM_NIST_HYBRID },
            { "-- 下面为警告选项 --",              KEX_WARN }
        };

        /* Set up the "密钥交换算法优先级" box. */
        /* (kexlist assumed to contain all algorithms) */
        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);
        for (i = 0; i < KEX_MAX; i++) {
            int k = conf_get_int_int(conf, CONF_ssh_kexlist, i);
            int j;
            const char *kstr = NULL;
            for (j = 0; j < (sizeof kexes) / (sizeof kexes[0]); j++) {
                if (kexes[j].k == k) {
                    kstr = kexes[j].s;
                    break;
                }
            }
            dlg_listbox_addwithid(ctrl, dlg, kstr, k);
        }
        dlg_update_done(ctrl, dlg);

    } else if (event == EVENT_VALCHANGE) {
        int i;

        /* Update array to match the list box. */
        for (i=0; i < KEX_MAX; i++)
            conf_set_int_int(conf, CONF_ssh_kexlist, i,
                             dlg_listbox_getid(ctrl, dlg, i));
    }
}

static void hklist_handler(dlgcontrol *ctrl, dlgparam *dlg,
                           void *data, int event)
{
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        int i;

        static const struct { const char *s; int k; } hks[] = {
            { "Ed25519",               HK_ED25519 },
            { "Ed448",                 HK_ED448 },
            { "ECDSA",                 HK_ECDSA },
            { "DSA",                   HK_DSA },
            { "RSA",                   HK_RSA },
            { "-- 下面为警告选项 --", HK_WARN }
        };

        /* Set up the "主机密钥算法优先级" box. */
        /* (hklist assumed to contain all algorithms) */
        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);
        for (i = 0; i < HK_MAX; i++) {
            int k = conf_get_int_int(conf, CONF_ssh_hklist, i);
            int j;
            const char *kstr = NULL;
            for (j = 0; j < lenof(hks); j++) {
                if (hks[j].k == k) {
                    kstr = hks[j].s;
                    break;
                }
            }
            dlg_listbox_addwithid(ctrl, dlg, kstr, k);
        }
        dlg_update_done(ctrl, dlg);

    } else if (event == EVENT_VALCHANGE) {
        int i;

        /* Update array to match the list box. */
        for (i=0; i < HK_MAX; i++)
            conf_set_int_int(conf, CONF_ssh_hklist, i,
                             dlg_listbox_getid(ctrl, dlg, i));
    }
}

static void printerbox_handler(dlgcontrol *ctrl, dlgparam *dlg,
                               void *data, int event)
{
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        int nprinters, i;
        printer_enum *pe;
        const char *printer;

        dlg_update_start(ctrl, dlg);
        /*
         * Some backends may wish to disable the drop-down list on
         * this edit box. Be prepared for this.
         */
        if (ctrl->editbox.has_list) {
            dlg_listbox_clear(ctrl, dlg);
            dlg_listbox_add(ctrl, dlg, PRINTER_DISABLED_STRING);
            pe = printer_start_enum(&nprinters);
            for (i = 0; i < nprinters; i++)
                dlg_listbox_add(ctrl, dlg, printer_get_name(pe, i));
            printer_finish_enum(pe);
        }
        printer = conf_get_str(conf, CONF_printer);
        if (!printer)
            printer = PRINTER_DISABLED_STRING;
        dlg_editbox_set(ctrl, dlg, printer);
        dlg_update_done(ctrl, dlg);
    } else if (event == EVENT_VALCHANGE) {
        char *printer = dlg_editbox_get(ctrl, dlg);
        if (!strcmp(printer, PRINTER_DISABLED_STRING))
            printer[0] = '\0';
        conf_set_str(conf, CONF_printer, printer);
        sfree(printer);
    }
}

static void codepage_handler(dlgcontrol *ctrl, dlgparam *dlg,
                             void *data, int event)
{
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        int i;
        const char *cp, *thiscp;
        dlg_update_start(ctrl, dlg);
        thiscp = cp_name(decode_codepage(conf_get_str(conf,
                                                      CONF_line_codepage)));
        dlg_listbox_clear(ctrl, dlg);
        for (i = 0; (cp = cp_enumerate(i)) != NULL; i++)
            dlg_listbox_add(ctrl, dlg, cp);
        dlg_editbox_set(ctrl, dlg, thiscp);
        conf_set_str(conf, CONF_line_codepage, thiscp);
        dlg_update_done(ctrl, dlg);
    } else if (event == EVENT_VALCHANGE) {
        char *codepage = dlg_editbox_get(ctrl, dlg);
        conf_set_str(conf, CONF_line_codepage,
                     cp_name(decode_codepage(codepage)));
        sfree(codepage);
    }
}

static void sshbug_handler(dlgcontrol *ctrl, dlgparam *dlg,
                           void *data, int event)
{
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        /*
         * We must fetch the previously configured value from the Conf
         * before we start modifying the drop-down list, otherwise the
         * spurious SELCHANGE we trigger in the process will overwrite
         * the value we wanted to keep.
         */
        int oldconf = conf_get_int(conf, ctrl->context.i);
        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);
        dlg_listbox_addwithid(ctrl, dlg, "自动", AUTO);
        dlg_listbox_addwithid(ctrl, dlg, "关", FORCE_OFF);
        dlg_listbox_addwithid(ctrl, dlg, "开", FORCE_ON);
        switch (oldconf) {
          case AUTO:      dlg_listbox_select(ctrl, dlg, 0); break;
          case FORCE_OFF: dlg_listbox_select(ctrl, dlg, 1); break;
          case FORCE_ON:  dlg_listbox_select(ctrl, dlg, 2); break;
        }
        dlg_update_done(ctrl, dlg);
    } else if (event == EVENT_SELCHANGE) {
        int i = dlg_listbox_index(ctrl, dlg);
        if (i < 0)
            i = AUTO;
        else
            i = dlg_listbox_getid(ctrl, dlg, i);
        conf_set_int(conf, ctrl->context.i, i);
    }
}

static void sshbug_handler_manual_only(dlgcontrol *ctrl, dlgparam *dlg,
                                       void *data, int event)
{
    /*
     * This is just like sshbug_handler, except that there's no 'Auto'
     * option. Used for bug workaround flags that can't be
     * autodetected, and have to be manually enabled if they're to be
     * used at all.
     */
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        int oldconf = conf_get_int(conf, ctrl->context.i);
        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);
        dlg_listbox_addwithid(ctrl, dlg, "关", FORCE_OFF);
        dlg_listbox_addwithid(ctrl, dlg, "开", FORCE_ON);
        switch (oldconf) {
          case FORCE_OFF: dlg_listbox_select(ctrl, dlg, 0); break;
          case FORCE_ON:  dlg_listbox_select(ctrl, dlg, 1); break;
        }
        dlg_update_done(ctrl, dlg);
    } else if (event == EVENT_SELCHANGE) {
        int i = dlg_listbox_index(ctrl, dlg);
        if (i < 0)
            i = FORCE_OFF;
        else
            i = dlg_listbox_getid(ctrl, dlg, i);
        conf_set_int(conf, ctrl->context.i, i);
    }
}

/*
 * cn: 目录名上限。目录只做一级，名字只出现在列表行里，64 字节够用；
 * 放在这里是因为 struct sessionsaver_data 拿它当定长字段（见 cur_folder）。
 */
#define CN_FOLDER_NAME_MAX  64

struct sessionsaver_data {
    dlgcontrol *hostbox;        /* 上方「主机名称(或IP地址)」输入框 */
    dlgcontrol *portbox;        /* 旁边「端口」输入框，随历史条目一起回填 */
    dlgcontrol *userbox;        /* cn: 「用户名」输入框 */
    dlgcontrol *passbox;        /* cn: 「凭据（密码）」输入框 */
    dlgcontrol *listbox;
    dlgcontrol *savebutton, *delbutton;
    dlgcontrol *resetbutton;    /* cn: 「清空↑」只重置表单填写（不动会话历史条目） */
    dlgcontrol *initbutton;     /* cn: 「初始化」恢复软件默认配置 */
    dlgcontrol *logbutton;      /* cn: 本次连接记录会话日志（复选框） */
    dlgcontrol *savebutton2;    /* cn: 本次是否写入已保存会话（复选框，默认勾选） */
    dlgcontrol *loadkeybutton;  /* cn: 凭据框右侧的「载入密钥」 */
    dlgcontrol *protradio;      /* cn: 「连接类型」单选组，历史条目回填协议后要刷新 */
    /*
     * cn: 密码框当前是否明文显示。切页会销毁重建面板控件，重建出来的
     * 密码框又退回 ES_PASSWORD 的掩码态，所以状态得存在这里，每次面板
     * 刷新再照它施加一遍。
     */
    bool pass_plain;
    dlgcontrol *xferbutton;     /* cn: 「连接」左侧的「文件传输」 */
    dlgcontrol *okbutton, *cancelbutton;
    /*
     * cn: 凭据框在 SSH 下的原始宽度、它的左边界，以及它最多能延伸到
     * 哪（主机组框的内右边界）。非 SSH 协议下「密钥」按钮隐藏，凭据框
     * 要吃掉那 15% 的空白；切回 SSH 时按这几个值还原，所以必须记住
     * 而不能现算 —— 现算会拿到已经拉宽后的宽度，越切越宽。
     * 三者都在会话页布局时填入，0 表示尚未记下（此时不做伸缩）。
     */
    int passbox_base_width;
    int passbox_left;
    int passbox_max_right;
    struct recent_conn *history; /* recent connections, newest first */
    int nhistory;
    /*
     * cn: 会话目录（只做一级）。folders 与 history 一起在 refresh_history
     * 里重读，nfolders 是它的长度；目录行在列表里的 id 由下标编码而来。
     */
    char **folders;
    int nfolders;
    /*
     * cn: history / folders 是否已从注册表读过。
     *
     * refresh_history 以前每次（过滤词每敲一个字、进目录、重命名回填）
     * 都重读一遍注册表，纯属白扔。改为缓存在这两个字段里：本模块内的
     * 增删改名会显式置 false，切换回会话页时也置 false，其余情况直接
     * 复用内存里的列表。外部程序手改注册表要等下次强制刷新才看得到，
     * 这个降级可以接受。
     */
    bool history_loaded;
    /*
     * cn: 会话历史过滤词（主机名输入框的内容）。
     * NULL 或空串表示不过滤；非空时 refresh_history 只列 host / label
     * 含该子串的会话，目录行显示其内命中的条目数。
     */
    char *cn_filter;
    /*
     * cn: 当前「进入」了哪个目录，空串表示停在根层。
     *
     * 这是导航状态而不是持久化状态：关掉配置框就回根层，跟资源管理器
     * 重新打开时回到某个固定起点一样，不需要记住上次进了哪。
     * 按名字存而不是按下标：目录删掉或改名后下标会移位。
     */
    char cur_folder[CN_FOLDER_NAME_MAX];
    dlgcontrol *newfolderbutton; /* cn: 「新目录」，位于「删除」正上方 */
    bool midsession;
};

/*
 * 进入「操作中」：把触发那个按钮改成红字「停止」，另一个按钮保持原
 * 文案但置灰（不可点）—— 只允许停当前这个操作，不让人误以为两个都
 * 能独立停（2026-12-04 主人选定）。
 */
static void cn_op_begin(dlgparam *dlg, struct sessionsaver_data *ssd,
                        int kind)
{
    cn_op_kind = kind;
    cn_op_stop_requested = false;
    if (kind == CN_OP_CONNECT) {
        cn_set_button_label(dlg, ssd->okbutton, CN_OP_TEXT_STOP);
        cn_set_button_stopping(dlg, ssd->okbutton, true);
        set_button_muted(dlg, ssd->xferbutton, true);
    } else {
        cn_set_button_label(dlg, ssd->xferbutton, CN_OP_TEXT_STOP);
        cn_set_button_stopping(dlg, ssd->xferbutton, true);
        set_button_muted(dlg, ssd->okbutton, true);
    }
}

/* 退出「操作中」：恢复文案与配色，把选择权交回给正常刷新逻辑。 */
static void cn_op_end(dlgparam *dlg, struct sessionsaver_data *ssd)
{
    cn_set_button_label(dlg, ssd->okbutton, CN_OP_TEXT_CONNECT);
    cn_set_button_stopping(dlg, ssd->okbutton, false);
    if (ssd->xferbutton) {
        cn_set_button_label(dlg, ssd->xferbutton, CN_OP_TEXT_XFER);
        cn_set_button_stopping(dlg, ssd->xferbutton, false);
    }
    cn_op_kind = CN_OP_NONE;
}


static void sessionsaver_data_free(void *ssdv)
{
    struct sessionsaver_data *ssd = (struct sessionsaver_data *)ssdv;
    /* cn: 别让输入框 handler 继续指向已释放的按钮集合。 */
    if (cn_session_ssd == ssd)
        cn_session_ssd = NULL;
    free_recent_conns(ssd->history, ssd->nhistory);
    free_recent_folders(ssd->folders, ssd->nfolders);
    sfree(ssd->cn_filter);
    sfree(ssd);
}

/*
 * cn: 由当前主机名输入框内容更新过滤词并刷新会话历史（实现）。
 * 四个输入框由用户改动后都调它；程序回填期间由 cn_history_refilling
 * 挡掉，避免选中历史条目反而激活筛选。
 */
static void cn_filter_history_from_host(dlgparam *dlg, Conf *conf)
{
    if (cn_history_refilling || !cn_session_ssd)
        return;

    sfree(cn_session_ssd->cn_filter);
    cn_session_ssd->cn_filter = NULL;

    /* 串口模式下主机名框是串口选择器，不做历史过滤。 */
    if (conf_get_int(conf, CONF_protocol) == PROT_SERIAL) {
        refresh_history(cn_session_ssd, dlg, CN_NO_SELECT);
        return;
    }

    if (cn_session_ssd->hostbox) {
        char *typed = dlg_editbox_get(cn_session_ssd->hostbox, dlg);
        if (typed && *typed)
            cn_session_ssd->cn_filter = typed;
        else
            sfree(typed);
    }
    refresh_history(cn_session_ssd, dlg, CN_NO_SELECT);
}

/*
 * cn: 只刷新「用户名」框（声明见上方，这里是实现）。
 */
static void cn_refresh_userbox(dlgparam *dlg)
{
    if (cn_session_ssd && cn_session_ssd->userbox &&
        cn_session_ssd->userbox->handler)
        cn_session_ssd->userbox->handler(
            cn_session_ssd->userbox, dlg, dlg->data, EVENT_REFRESH);
}

/*
 * The list is drawn as a two-column table: host name on the left, port
 * on the right. A tab separates the fields, which is the standard way
 * for a dialog list to carry multi-column data; the port field is left
 * out entirely when no port is recorded so that the port column stays
 * empty rather than repeating the host.
 *
 * Keeping the port in its own field (rather than "host:port") matters
 * for two reasons: two entries for the same host on different ports
 * stay tellable apart, and the port always lines up in one column
 * instead of drifting with the length of the host name.
 */
static char *recent_entry_text(const struct recent_conn *rc)
{
    /*
     * cn: 用户改过显示名就画显示名，否则画真实主机名。右列永远是端口 ——
     * 改名不改连接目标，端口也就没有理由跟着变。
     */
    const char *shown = (rc->label && rc->label[0]) ? rc->label : rc->host;

    if (rc->port > 0)
        return dupprintf("%s\t%d", shown, rc->port);
    return dupprintf("%s\t", shown);
}

/*
 * cn: 会话页底部那两个按钮的可用状态。
 *
 * 需求要求「主机名与端口都非空才可点」，同时在不可点状态下点击还要
 * 弹提示。这两件事在 Windows 上互斥 —— EnableWindow(FALSE) 之后按钮
 * 根本收不到 WM_COMMAND。因此这里用视觉弱化代替真正的禁用：按钮依然
 * 可点，只是文字画成灰色，点下去由处理器负责弹提示。
 *
 * 判断用 Conf 里的实际值，而不是控件上显示的文字，这样会话列表回填、
 * 协议切换改端口等路径都能自动跟上。
 */
static bool session_page_inputs_filled(Conf *conf)
{
    const char *host = conf_get_str(conf, CONF_host);
    int protocol = conf_get_int(conf, CONF_protocol);

    if (protocol == PROT_SERIAL)
        return conf_get_str(conf, CONF_serline)[0] != 0;

    if (!host || !host[0])
        return false;

    if (protocol == PROT_TELNET)
        return conf_get_str(conf, CONF_host)[0] != 0;

    /*
     * SSH / Telnet 都要求端口有值。端口框里显示空白等价于「未填写」，
     * 上游用 0 表示这种状态（见 config_port_handler）。
     */
    return conf_get_int(conf, CONF_port) != 0;
}

/*
 * cn: SSH 下「四项填齐」的判定 —— 主机名、端口、用户名、凭据。
 *
 * 这是「点连接/传输就直接进会话、不再弹身份验证」的前提条件。四项齐
 * 了才有把握跳过一次交互：用户名给了 CONF_username，SSH 不问 login as；
 * 凭据给了自动应答槽位，SSH 不问 password。
 *
 * 与 session_page_inputs_filled 分开，是因为后者还要服务 Telnet 和串口，
 * 那两个协议既没有用户名也不是口令认证，不该被这道门拦住。
 */
static bool session_ssh_creds_filled(Conf *conf)
{
    if (!session_page_inputs_filled(conf))
        return false;
    if (!conf_get_str_ambi(conf, CONF_username, NULL)[0])
        return false;
    /*
     * 密码与私钥是同级凭据，任一就绪即可（原先只认密码，填了私钥的
     * 合法组合会被误判成「缺凭据」）。私钥在 CONF_keyfile，路径非空
     * 即已配置。
     */
    if (cmdline_have_password())
        return true;
    return conf_get_filename(conf, CONF_keyfile)->utf8path[0] != '\0';
}

/*
 * cn: 指出四项里到底缺了哪项，给用户一句能照着补的提示。
 * 齐了返回 NULL。
 */
static char *cn_ssh_creds_missing(Conf *conf)
{
    if (!session_page_inputs_filled(conf))
        return dupstr("请先填齐主机名称（或 IP 地址）和端口号。");
    if (!conf_get_str_ambi(conf, CONF_username, NULL)[0])
        return dupstr("文件传输需要用户名，请先填写「用户名」。");
    if (!cmdline_have_password() &&
        !conf_get_filename(conf, CONF_keyfile)->utf8path[0])
        return dupstr("文件传输需要凭据，请在「凭据（密码）」框中填写"
                      "密码，或点「密钥」选择私钥文件。");
    return NULL;
}

/*
 * cn: 把某个按钮画成「弱化」或「正常」样式。
 *
 * 做法是给按钮挂一个自绘子类，把文字画成灰色（未填齐）或恢复默认
 * 的窗口文字色（填齐），不改 EnableWindow —— 按钮始终可以接收点击，
 * 这样「不可点状态下点击要弹提示」才做得到。
 */
static void set_button_muted(dlgparam *dlg, dlgcontrol *ctrl, bool muted)
{
    int id;

    if (!ctrl)
        return;
    id = dlg_get_ctrl_base_id(dlg, ctrl);
    if (id < 0)
        return;
    dlg_set_button_muted(dlg, id, muted);
}

/*
 * cn: 把「明文显示」状态施加到密码框上。
 *
 * 早先这里还要顺带改「显 / 隐」按钮的文案；现在切换入口是密码框内部
 * 那颗眼睛图标，状态由图标自己画的斜杠表示（掩码态有斜杠、明文态没
 * 有），不需要再维护一段文案。
 */
static void cn_apply_pass_plain(struct sessionsaver_data *ssd,
                                dlgparam *dlg)
{
    if (ssd->passbox)
        dlg_editbox_set_plain(dlg, ssd->passbox, ssd->pass_plain);
}

/*
 * cn: 会话页最近一次刷新用的 dlg。
 *
 * 密码框里的眼睛图标是个自绘子窗口，它只认窗口句柄，拿不到 config.c
 * 的 dlg 参数，所以把 dlg 记在这儿供回调使用。配置框全局只有一个，
 * 静态变量够用。
 */
static dlgparam *cn_session_dlg;

/* cn: 眼睛图标被点击 —— 切明文 / 掩码。 */
static void cn_passbox_eye_toggled(void *ctx)
{
    struct sessionsaver_data *ssd = (struct sessionsaver_data *)ctx;

    if (!ssd || !cn_session_dlg || !ssd->passbox)
        return;
    ssd->pass_plain = !ssd->pass_plain;
    cn_apply_pass_plain(ssd, cn_session_dlg);
}

/*
 * cn: 会话页输入框的清除按钮回调（主机名 / 端口 / 用户名）。
 *
 * 为什么不能只清 Edit 文本、靠通知让 handler 同步 Conf：
 *   - 主机名、端口是 combobox，内部 Edit 的 EN_CHANGE 会被 combo 翻译成
 *     CBN_EDITCHANGE 才发到对话框；直接给 combo 发 EN_CHANGE 在
 *     controls.c 里被当成无效通知丢掉。
 *   - 端口 handler 对空串直接 return，根本不会清 CONF_port。
 * 所以这里显式清 Conf，再手动补发正确的通知、刷新按钮状态。
 *
 * ctx 是一个 int 标记（INT_PTR），区分清的是哪个框；ssd/dlg/conf 从
 * 全局槽位取（配置框全局只有一个，沿用眼睛图标那套静态变量）。
 */
enum { CN_CLEAR_HOST = 1, CN_CLEAR_PORT, CN_CLEAR_USER };

/*
 * cn: 取 combobox 的顶层窗口句柄（窗口 id = base_id+1）。
 * 清除图标挂在它上面才能贴到 combo 最右侧的箭头区。
 */
static HWND cn_combo_hwnd(dlgparam *dlg, dlgcontrol *ctrl)
{
    int id = dlg_get_ctrl_base_id(dlg, ctrl);
    if (id < 0 || !dlg->hwnd)
        return NULL;
    return GetDlgItem(dlg->hwnd, id + 1);
}

/*
 * cn: 取 combobox 的内部 Edit 句柄。
 *
 * dlg_ctrl_get_hwnd 对 combo 返回的是 combo 顶层（平局时甚至可能是
 * 标签 STATIC），清除图标要挂在真正能收键盘输入的内部 Edit 上，
 * 才能用 EM_SETMARGINS 让出右边距。combo 窗口 id = base_id+1。
 */
static HWND cn_combo_inner_edit(dlgparam *dlg, dlgcontrol *ctrl)
{
    HWND cmb = cn_combo_hwnd(dlg, ctrl);
    if (!cmb)
        return NULL;
    /* combo 的下拉列表类名不是 EDIT，找到的就是内部编辑子窗口。 */
    return FindWindowExW(cmb, NULL, L"EDIT", NULL);
}

static void cn_session_clear_field(HWND edit, void *ctx)
{
    int which = (int)(INT_PTR)ctx;
    dlgparam *dlg = cn_session_dlg;
    Conf *conf;
    struct sessionsaver_data *ssd = cn_session_ssd;

    if (!dlg || !ssd)
        return;
    conf = (Conf *)dlg->data;
    if (!conf)
        return;

    switch (which) {
      case CN_CLEAR_HOST:
        SetWindowTextW(edit, L"");
        conf_set_str(conf, CONF_host, "");
        /* combobox：补发 CBN_EDITCHANGE（combo 的窗口 id = base+1）。 */
        {
            int id = dlg_get_ctrl_base_id(dlg, ssd->hostbox) + 1;
            HWND cmb = GetDlgItem(dlg->hwnd, id);
            if (cmb)
                SendMessageW(dlg->hwnd, WM_COMMAND,
                             MAKEWPARAM(id, CBN_EDITCHANGE), (LPARAM)cmb);
        }
        break;
      case CN_CLEAR_PORT:
        SetWindowTextW(edit, L"");
        conf_set_int(conf, CONF_port, 0);
        {
            int id = dlg_get_ctrl_base_id(dlg, ssd->portbox) + 1;
            HWND cmb = GetDlgItem(dlg->hwnd, id);
            if (cmb)
                SendMessageW(dlg->hwnd, WM_COMMAND,
                             MAKEWPARAM(id, CBN_EDITCHANGE), (LPARAM)cmb);
        }
        break;
      case CN_CLEAR_USER:
        SetWindowTextW(edit, L"");
        conf_set_str(conf, CONF_username, "");
        /* 纯 Edit：补发 EN_CHANGE 给对话框。 */
        SendMessageW(dlg->hwnd, WM_COMMAND,
                     MAKEWPARAM(GetDlgCtrlID(edit), EN_CHANGE), (LPARAM)edit);
        break;
      default:
        return;
    }

    cn_session_buttons_changed(dlg, conf);
}

/*
 * cn: 把登录输入恢复成初始默认状态（不改连接类型）。
 *
 * 网络类协议：主机名空、端口取协议默认端口、用户名空、密码空。
 * 串口：串口参数现在是「串口配置」里的真实持久配置，切换协议不再把
 * 它们打回默认值 —— 切走再切回还要接着用；这里只清用户名与密码。
 *
 * 调用方负责设置 cn_history_refilling：这是程序回填，不是用户改动，
 * 不该触发历史过滤。密码不在 Conf 里，存在 cmdline 槽位，要清槽位
 * 并发回填闸门清显示。
 */
static void cn_reset_login_fields(struct sessionsaver_data *ssd,
                                  dlgparam *dlg, Conf *conf, int proto)
{
    if (proto != PROT_SERIAL) {
        const struct BackendVtable *nvt = backend_vt_from_proto(proto);
        conf_set_str(conf, CONF_host, "");
        conf_set_int(conf, CONF_port, nvt ? nvt->default_port : 0);
    }
    conf_set_str(conf, CONF_username, "");

    cn_passbox_refilling = true;
    if (ssd->passbox)
        dlg_editbox_set(ssd->passbox, dlg, "");
    cn_passbox_refilling = false;
    cmdline_set_password(NULL);

    /* 让三组控件按新的 Conf 重读一次（串口下拉也在这里重灌）。 */
    if (ssd->hostbox)
        dlg_refresh(ssd->hostbox, dlg);
    if (ssd->portbox)
        dlg_refresh(ssd->portbox, dlg);
    if (ssd->userbox)
        dlg_refresh(ssd->userbox, dlg);
}

/*
 * cn: 切换连接类型后，把会话页四项输入恢复默认值，并取消历史列表中
 * 的选中行（2026-12-05 主人要求）。
 *
 * 「恢复默认」是程序行为，不是用户清空：回填闸门要立起来，防止
 * dlg_editbox_set 发出的 EN_CHANGE 把历史过滤联动或密码清空语义
 * 搅乱。取消选中直接发 LB_SETCURSEL(-1)，不走 select_history_entry ——
 * 后者会把列表条目回填进表单，正好与清空相反；而且必须放在历史列表
 * 按新主机名重建之后，否则重建会按旧选中把它复活。
 */
static void cn_reset_session_inputs(struct sessionsaver_data *ssd,
                                    dlgparam *dlg, Conf *conf, int newproto)
{
    cn_history_refilling = true;
    cn_reset_login_fields(ssd, dlg, conf, newproto);
    cn_history_refilling = false;

    /* 主机名已空：重建历史列表（清空过滤），再把选中行取消。 */
    cn_filter_history_from_host(dlg, conf);
    if (ssd->listbox)
        dlg_listbox_select(ssd->listbox, dlg, -1);

    refresh_session_buttons(ssd, dlg, conf);
}

/*
 * cn: 「初始化」—— 一键恢复软件内置的默认配置（2026-12-07 主人要求）。
 *
 * 用一份不存在的会话名走 load_settings：注册表读不到任何值，所有项都
 * 落到程序内置默认（含本分支调整过的新默认、默认高亮规则、调色板等），
 * 但不影响已保存的「默认设置」—— 是否落盘仍由用户点「保存」决定。
 *
 * 历史会话、目录与密码槽位属于用户数据/一次性状态：历史与目录保留，
 * 密码槽位、记录日志与「保存会话」两个一次性意图清零。重置后整框刷新，
 * 连接类型回到默认 SSH。
 */
static void cn_restore_factory_defaults(struct sessionsaver_data *ssd,
                                        dlgparam *dlg, Conf *conf)
{
    Conf *def = conf_new();

    /* 不存在的会话名：load_settings 返回 false，但仍按默认值填满 Conf。 */
    load_settings("cn-initialize-factory-defaults", def);
    conf_copy_into(conf, def);
    conf_free(def);

    /* 一次性意图与回填状态清零。 */
    cn_reset_log_request();
    cn_reset_save_session_request();
    serial_fallback_reset();
    cmdline_set_password(NULL);
    cn_password_cleared_by_user = false;
    ssd->pass_plain = false;

    /* 回到根层、清掉历史过滤词。 */
    ssd->cur_folder[0] = '\0';
    sfree(ssd->cn_filter);
    ssd->cn_filter = NULL;

    /* 整框按新 Conf 重读一遍：协议单选、串口配置、历史列表都会回位。 */
    dlg_refresh(NULL, dlg);
    dlg_update_apply_buttons(dlg);
}

/*
 * cn: 把会话页组框标题在「已保存的会话」与「串口配置」之间切换。
 *
 * 组框是按 ctrl_getset 的 boxtitle 创建的普通 BUTTON（BS_GROUPBOX），
 * 没有对应的 dlgcontrol，只能按文字找到窗口再改标题。两种标题都认，
 * 避免反复刷新时找不到。
 */
static void cn_set_saved_group_title(dlgparam *dlg, bool serial)
{
    HWND hwnd = (HWND)dlg_get_platform_window(dlg);
    wchar_t *title_saved, *title_serial, *want, *other;
    HWND h;

    if (!hwnd)
        return;

    title_saved = dup_mb_to_wc(CP_UTF8, "已保存的会话");
    title_serial = dup_mb_to_wc(CP_UTF8, "串口配置");
    want = serial ? title_serial : title_saved;
    other = serial ? title_saved : title_serial;

    h = NULL;
    while ((h = FindWindowEx(hwnd, h, "Button", NULL)) != NULL) {
        wchar_t text[64];

        if (!GetWindowTextW(h, text, lenof(text)))
            continue;
        if (!wcscmp(text, want))
            break;                 /* 已是目标标题 */
        if (!wcscmp(text, other)) {
            SetWindowTextW(h, want);
            break;
        }
    }

    sfree(title_saved);
    sfree(title_serial);
}

/*
 * cn: 串口模式下面板形态切换（2026-12-07 主人要求）。
 *
 * 「已保存的会话」组框改名「串口配置」；历史列表框隐藏，在原位置盖上
 * 5 行「标签 + 下拉框」（原生 ComboBox），右侧按钮/复选框保持原样。
 * 切回 SSH / Telnet 时销毁下拉框、恢复历史列表。
 */
static void cn_ser_ui_create(struct sessionsaver_data *ssd, dlgparam *dlg);
static void cn_ser_ui_sync(dlgparam *dlg);

static void cn_sync_serial_ui(struct sessionsaver_data *ssd, dlgparam *dlg,
                              bool serial)
{
    HWND dlgwnd = (HWND)dlg_get_platform_window(dlg);
    HWND listwnd = NULL;
    int base = ssd->listbox ? dlg_get_ctrl_base_id(dlg, ssd->listbox) : -1;

    cn_set_saved_group_title(dlg, serial);

    /*
     * cn: 串口模式下历史列表被隐藏，「新目录 / 删除」没有作用对象，
     * 统一置灰成不可点态；切回网络协议再恢复。muted 只是视觉样式，
     * 点击仍会派发，真正的拦截在 sessionsaver_handler 里。
     */
    set_button_muted(dlg, ssd->newfolderbutton, serial);
    set_button_muted(dlg, ssd->delbutton, serial);

    if (base >= 0 && dlgwnd)
        listwnd = GetDlgItem(dlgwnd, base + 1);

    if (serial) {
        if (listwnd)
            ShowWindow(listwnd, SW_HIDE);
        cn_ser_ui_create(ssd, dlg);
        cn_ser_ui_sync(dlg);
    } else {
        cn_serial_ui_leave();
        if (listwnd)
            ShowWindow(listwnd, SW_SHOW);
    }
}

/*
 * cn: 按当前 Conf 刷新会话页三个按钮的外观与显隐。
 *
 *   「载入密钥」——仅在 SSH 协议下显示；主机名与端口填齐才显示为可用。
 *   「连接」    ——SSH/Telnet 要求主机名与端口填齐；串口只要选了串口。
 *
 * 明文切换不是按钮，而是密码框内部那颗眼睛图标，任何协议下都在。
 *
 * 三个按钮都在不可用状态下保持可点，点下去弹 CN_INPUT_INCOMPLETE_MSG。
 */
static void refresh_session_buttons(struct sessionsaver_data *ssd,
                                    dlgparam *dlg, Conf *conf)
{
    bool ssh = conf_get_int(conf, CONF_protocol) == PROT_SSH;
    bool serial = conf_get_int(conf, CONF_protocol) == PROT_SERIAL;
    bool filled = session_page_inputs_filled(conf);
    /*
     * cn: 两个按钮的门控故意不同。
     *
     *   「连接」    —— 只要主机名与端口填齐即可点。只填这两项时照旧
     *                 走原有流程（连接过程中再问用户名/密码）；四项都
     *                 填了则一路直达交互式会话，不再弹认证界面。
     *   「文件传输」—— 必须四项填齐才转为可点。传输窗口是个独立窗口，
     *                 里面没有输入框可以补认证信息，少了任何一项都只
     *                 能卡在连不上的状态，不如一开始就不放行。
     */
    bool creds_ready = ssh && session_ssh_creds_filled(conf);

    /*
     * cn: 串口模式先把列表区换成「串口配置」下拉框（中会话配置框也适用）。
     * 必须在 midsession 提前返回之前处理，否则串口会话的「更改设置」
     * 会看到一张被清空的旧列表。
     */
    cn_sync_serial_ui(ssd, dlg, serial);

    if (ssd->midsession)
        return;

    /* 眼睛图标是自绘子窗口，回调里拿不到 dlg，记一份给它用。 */
    cn_session_dlg = dlg;

    /*
     * 「载入密钥」只对 SSH 有意义：串口、Telnet 下没有任何密钥认证
     * 可言，按钮直接隐藏（连同它所占的格子一起让给列表）。
     */
    if (ssd->loadkeybutton) {
        int id = dlg_get_ctrl_base_id(dlg, ssd->loadkeybutton);
        if (id >= 0)
            dlg_set_ctrl_visible(dlg, id, ssh);
        /* 按钮本身只要目标填了就可以点，与认证方式无关。 */
        set_button_muted(dlg, ssd->loadkeybutton, !filled);
    }

    /*
     * cn: 「记录日志」复选框的勾选态跟着意图走。
     *
     * 切页回来时控件是新建的，勾选态回到未勾选 —— 若此时意图还开着，
     * 复选框就会显示成未开启，与实际状态对不上。所以每次刷新都按静态
     * 槽位重新施加一遍。
     *
     * dlg_get_ctrl_base_id 的存活检查不能省：refresh_session_buttons 在
     * 切到别的页之后仍会被调用，那时本页控件已经销毁，直接拿指针去
     * dlg_findbyctrl 会命中 assert（曾导致点「密钥」必崩）。
     */
    if (ssd->logbutton && dlg_get_ctrl_base_id(dlg, ssd->logbutton) >= 0)
        dlg_checkbox_set(ssd->logbutton, dlg, cn_session_logtype_request != 0);

    /*
     * cn: 「密钥」藏起来之后，它右边那 15% 的列宽就空着了，凭据框右
     * 边会平白多出一段留白。这里让凭据框接着往右长，吃掉这段空白。
     *
     * 隐藏只是 ShowWindow，布局不会重排，所以宽度得自己给。
     *
     * 基准值（SSH 下的宽度、左边界）只在第一次拿到有效尺寸时记一次：
     * 必须趁协议还是 SSH 的时候记，否则记下来的就是已经拉宽的值。
     * 延伸的右边界用「端口框右端」—— 它和主机名框是同一组的两列，
     * 合起来占满整行，所以端口框的右端就是本页输入区的自然右界，
     * 凭据框拉到那里正好与上方两框右端对齐。
     */
    if (ssd->passbox && ssd->portbox) {
        int pw = dlg_get_ctrl_width(dlg, ssd->passbox);
        int pl = dlg_get_ctrl_left(dlg, ssd->passbox);
        int pr = dlg_get_ctrl_left(dlg, ssd->portbox);
        int pwid = dlg_get_ctrl_width(dlg, ssd->portbox);

        /*
         * cn: 延伸的右边界永远取「端口框右端」——它和主机名框是同一组
         * 的两列，合起来占满整行，右端就是本页输入区的自然右界，凭据
         * 框拉到那里正好与上方两框右端对齐。
         *
         * 别改用「密钥」按钮左沿当边界：密钥只在 SSH 下显示，而拉宽
         * 恰恰只发生在非 SSH 下。若在 SSH 下把密钥左沿记成边界，切到
         * 串口后凭据框只长到密钥原来的位置就停住，右边空出一截 ——
         * 这就是「切串口密码框不延长」的回归，务必保持这里用端口框
         * 右端。
         */
        if (ssd->passbox_base_width <= 0 && pw > 0 && pl >= 0) {
            ssd->passbox_base_width = pw;
            ssd->passbox_left = pl;
        }
        if (pr >= 0 && pwid > 0)
            ssd->passbox_max_right = pr + pwid;

        {
            int width = ssd->passbox_base_width;
            if (!ssh && ssd->passbox_max_right > ssd->passbox_left) {
                int wide = ssd->passbox_max_right - ssd->passbox_left;
                if (wide > width)
                    width = wide;
            }
            if (width > 0)
                dlg_set_ctrl_width(dlg, ssd->passbox, width);
        }
    }

    /*
     * cn: 明文显示状态跟着刷新走。切页回来密码框是新建的，又回到掩码
     * 态，用户明明开着明文却被悄悄盖回去，这里照 pass_plain 重施加。
     * 存活检查的理由同上面的「记录日志」复选框：切到别的页之后本页
     * 控件已销毁，直接拿指针去 dlg_findbyctrl 会命中 assert。
     *
     * 顺带把框内的清除 / 眼睛图标装回去 —— 切页后是新控件，挂在旧
     * 控件上的子窗口已经跟着旧控件一起销毁了。
     */
    if (ssd->passbox && dlg_get_ctrl_base_id(dlg, ssd->passbox) >= 0) {
        HWND hpass = dlg_ctrl_get_hwnd(dlg, ssd->passbox);

        cn_apply_pass_plain(ssd, dlg);
        if (hpass)
            cn_passbox_icons_sync(hpass, cn_passbox_eye_toggled, ssd);
    }

    /*
     * cn: 主机名 / 端口 / 用户名 —— 复用凭据框那颗叉图标，一键清空。
     *
     * 主机名/端口是 combobox：图标挂在 combo 顶层（贴到最右侧箭头区），
     * EM_SETMARGINS 发给内部 Edit。用户名是纯 Edit，两者都是它自己。
     * ctx 传整数标记，回调里据此清对应的 Conf。
     *
     * 串口模式下这两个框变成「串口(N)」「波特率(P)」选择器，不需要清除
     * 按钮 —— 串口/波特率从列表选，没有清空语义。切到串口时移除，切回
     * SSH/Telnet 时再装回。
     */
    if (ssd->hostbox && dlg_get_ctrl_base_id(dlg, ssd->hostbox) >= 0) {
        HWND cmb = cn_combo_hwnd(dlg, ssd->hostbox);
        if (cmb) {
            if (serial) {
                cn_edit_clear_remove(cmb);
            } else {
                HWND hedit = cn_combo_inner_edit(dlg, ssd->hostbox);
                cn_clear_button_sync(cmb, hedit, false, cn_session_clear_field,
                                     NULL, (void *)(INT_PTR)CN_CLEAR_HOST);
            }
        }
    }
    if (ssd->portbox && dlg_get_ctrl_base_id(dlg, ssd->portbox) >= 0) {
        HWND cmb = cn_combo_hwnd(dlg, ssd->portbox);
        if (cmb) {
            if (serial) {
                cn_edit_clear_remove(cmb);
            } else {
                HWND pedit = cn_combo_inner_edit(dlg, ssd->portbox);
                cn_clear_button_sync(cmb, pedit, false, cn_session_clear_field,
                                     NULL, (void *)(INT_PTR)CN_CLEAR_PORT);
            }
        }
    }
    if (ssd->userbox && dlg_get_ctrl_base_id(dlg, ssd->userbox) >= 0) {
        HWND uedit = dlg_ctrl_get_hwnd(dlg, ssd->userbox);
        if (uedit)
            cn_clear_button_sync(uedit, uedit, false, cn_session_clear_field,
                                 NULL, (void *)(INT_PTR)CN_CLEAR_USER);
    }

    /*
     * cn: 操作进行中，触发那个按钮已是红字「停止」，不再参与普通置灰
     * 重算（否则会被填齐判断重新染灰）；另一个按钮维持置灰，表示此刻
     * 不能另起一个操作。
     */
    if (cn_op_kind != CN_OP_NONE) {
        if (cn_op_kind == CN_OP_CONNECT) {
            set_button_muted(dlg, ssd->okbutton, false);
            if (ssd->xferbutton)
                set_button_muted(dlg, ssd->xferbutton, true);
        } else {
            if (ssd->xferbutton)
                set_button_muted(dlg, ssd->xferbutton, false);
            set_button_muted(dlg, ssd->okbutton, true);
        }
        return;
    }

    set_button_muted(dlg, ssd->okbutton, !filled);

    /* 「文件传输」：SSH 且四项齐全，缺一不可。 */
    if (ssd->xferbutton)
        set_button_muted(dlg, ssd->xferbutton, !creds_ready);
}

/*
 * cn: 目录行在列表里的 id。
 *
 * 会话行的 id 仍然是它在 history 数组里的下标（0..nhistory-1）；目录行
 * 用一段负数。会话页里所有「取 id 当下标」的地方都带着 id >= 0 的守卫，
 * 负数 id 天然被当成空气，那些分支一行都不用改。
 */
#define CN_FOLDER_ID_BASE   (-1000)
#define CN_FOLDER_ID(f)     (CN_FOLDER_ID_BASE - (f))
#define CN_IS_FOLDER_ID(id) ((id) <= CN_FOLDER_ID_BASE)
#define CN_FOLDER_OF_ID(id) (CN_FOLDER_ID_BASE - (id))
/*
 * 「..」返回行的 id。刻意挑一个既不 >= 0（会话行）也不 <= -1000（目录行）
 * 的值：列表里每一处分类判断都只认这两段，-1 会落到所有分支之外，只有
 * 专门认它的双击和删除逻辑会处理它。
 */
#define CN_PARENT_ID        (-1)

/*
 * cn: 串口配置下拉框（2026-12-07 主人要求，改用图 2 那种「标签 + 下拉框」）。
 *
 * 串口模式下，「已保存的会话」整块换成「串口配置」：原历史列表框隐藏，
 * 在原位置盖 5 行原生 ComboBox；右侧的按钮/复选框保持原样不动。
 */
#define CN_SER_CTRL_BAUD     0
#define CN_SER_CTRL_DATABITS 1
#define CN_SER_CTRL_STOPBITS 2
#define CN_SER_CTRL_PARITY   3
#define CN_SER_CTRL_FLOW     4
#define CN_SER_CTRL_COUNT    5
/*
 * 下拉框的窗口 id。避开 winctrl 分配的 id 区间，dialog.c 在 WM_COMMAND
 * 里先按这段 id 判断，命中就交给 config.c 处理。
 */
#define CN_SER_CTRL_ID_BASE  0x7D00

static HWND cn_ser_label[CN_SER_CTRL_COUNT];
static HWND cn_ser_combo[CN_SER_CTRL_COUNT];

/*
 * cn: listbox 是 ANSI 控件，但本程序的 manifest 声明了
 * <activeCodePage>UTF-8</activeCodePage>（见 windows/putty.mft），
 * 进程内 GetACP() 就是 65001，ANSI 控件收发和 GDI 绘制都按 UTF-8
 * 解释。所以仓库内部的 UTF-8 char * 可以直接塞进控件，不用转码。
 */

/*
 * 目录行的显示文本：只有目录名与条目数，制表符保住两列分栏。行首的
 * 星标文件夹图标由列表自绘（controls.c + cn-folder-icon.c）负责，
 * 识别依据是行 id（CN_FOLDER_ID_BASE 往下排），文本里不再放前缀字符。
 *
 * 有内容时在后面带上条目数：根层视图不显示目录里的会话，会话被移进去
 * 就从列表上消失了，不给个数字用户会以为移丢了。
 */
static char *recent_folder_row_text(struct sessionsaver_data *ssd, int f)
{
    int i, n = 0;

    for (i = 0; i < ssd->nhistory; i++)
        if (ssd->history[i].folder &&
            !strcmp(ssd->history[i].folder, ssd->folders[f]) &&
            cn_recent_matches(&ssd->history[i], ssd->cn_filter))
            n++;

    if (n > 0)
        return dupprintf("%s (%d)\t", ssd->folders[f], n);
    return dupprintf("%s\t", ssd->folders[f]);
}

/* 目录名在 ssd->folders 里的下标，找不到返回 -1。 */
static int cn_folder_index(struct sessionsaver_data *ssd, const char *name)
{
    int f;

    if (!name || !*name)
        return -1;
    for (f = 0; f < ssd->nfolders; f++)
        if (!strcmp(ssd->folders[f], name))
            return f;
    return -1;
}

/*
 * cn: 把刚记进历史的那条连接归到当前所在的目录。
 *
 * 必须在 add_recent_conn 返回之后调用，不能指望它自己认路：它会把同
 * host/port/user 的旧条目整个继承过来（folder 一起继承），所以在目录
 * 里重连一条原本未归类的会话，它照样留在根层，自动归类就成了空话。
 *
 * 串口不记历史（端口框里是波特率而不是端口号），这里一并跳过。
 */
static void cn_adopt_current_folder(struct sessionsaver_data *ssd, Conf *conf)
{
    if (!ssd->cur_folder[0])
        return;
    if (conf_get_int(conf, CONF_protocol) == PROT_SERIAL)
        return;
    set_recent_conn_folder(conf_get_str(conf, CONF_host),
                           conf_get_int(conf, CONF_port),
                           conf_get_str_ambi(conf, CONF_username, NULL),
                           ssd->cur_folder);
}

/*
 * Refill the list box from the persistent history of recently used
 * connections.
 *
 * cn: 列表有两种视图，由 ssd->cur_folder 决定 ——
 *
 *   根层（cur_folder 为空）：先列目录行，再列未归类的会话。归了类的
 *   会话不在这里出现，跟资源管理器不在根目录铺开所有文件同理。
 *
 *   目录内（cur_folder 非空）：首行是「..」返回行，其下只有该目录里的
 *   会话。
 *
 * want_id 指定重建后要选中哪一行的 id，传 CN_NO_SELECT 则尽量保持当前
 * 选中不变。
 */
/* cn: 本模块改动了历史/目录，下一次 refresh_history 必须重读注册表。 */
static void cn_history_invalidate(struct sessionsaver_data *ssd)
{
    ssd->history_loaded = false;
}

/*
 * cn: 串口配置下拉框的选项表。停止位在 Conf 里以「半个位」为单位
 * （2=1、3=1.5、4=2）。
 */
struct cn_ser_choice {
    int value;
    const char *label;
};

static const struct cn_ser_choice cn_ser_baud_choices[] = {
    {1200, "1200"}, {2400, "2400"}, {4800, "4800"}, {9600, "9600"},
    {19200, "19200"}, {38400, "38400"}, {57600, "57600"},
    {115200, "115200"}, {230400, "230400"}, {460800, "460800"},
    {921600, "921600"},
};
static const struct cn_ser_choice cn_ser_databits_choices[] = {
    {5, "5"}, {6, "6"}, {7, "7"}, {8, "8"},
};
static const struct cn_ser_choice cn_ser_stopbits_choices[] = {
    {2, "1"}, {3, "1.5"}, {4, "2"},
};
static const struct cn_ser_choice cn_ser_parity_choices[] = {
    {SER_PAR_NONE, "无"}, {SER_PAR_ODD, "奇校验"},
    {SER_PAR_EVEN, "偶校验"}, {SER_PAR_MARK, "Mark"},
    {SER_PAR_SPACE, "Space"},
};
static const struct cn_ser_choice cn_ser_flow_choices[] = {
    {SER_FLOW_NONE, "无"}, {SER_FLOW_XONXOFF, "XON/XOFF"},
    {SER_FLOW_RTSCTS, "RTS/CTS"}, {SER_FLOW_DSRDTR, "DSR/DTR"},
};

#define CN_SER_NCHOICES(a) ((int)lenof(a))

static const struct cn_ser_choice *const cn_ser_choices[CN_SER_CTRL_COUNT] = {
    cn_ser_baud_choices, cn_ser_databits_choices, cn_ser_stopbits_choices,
    cn_ser_parity_choices, cn_ser_flow_choices,
};
static const int cn_ser_choice_count[CN_SER_CTRL_COUNT] = {
    CN_SER_NCHOICES(cn_ser_baud_choices),
    CN_SER_NCHOICES(cn_ser_databits_choices),
    CN_SER_NCHOICES(cn_ser_stopbits_choices),
    CN_SER_NCHOICES(cn_ser_parity_choices),
    CN_SER_NCHOICES(cn_ser_flow_choices),
};
static const char *const cn_ser_row_label[CN_SER_CTRL_COUNT] = {
    "波特率", "数据位", "停止位", "校验位", "流控制",
};

static int cn_serial_current_value(Conf *conf, int row)
{
    switch (row) {
      case CN_SER_CTRL_BAUD:
        return conf_get_int(conf, CONF_serspeed);
      case CN_SER_CTRL_DATABITS:
        return conf_get_int(conf, CONF_serdatabits);
      case CN_SER_CTRL_STOPBITS:
        return conf_get_int(conf, CONF_serstopbits);
      case CN_SER_CTRL_PARITY:
        return conf_get_int(conf, CONF_serparity);
      default:
        return conf_get_int(conf, CONF_serflow);
    }
}

static void cn_serial_set_value(Conf *conf, int row, int value)
{
    switch (row) {
      case CN_SER_CTRL_BAUD:
        conf_set_int(conf, CONF_serspeed, value);
        break;
      case CN_SER_CTRL_DATABITS:
        conf_set_int(conf, CONF_serdatabits, value);
        break;
      case CN_SER_CTRL_STOPBITS:
        conf_set_int(conf, CONF_serstopbits, value);
        break;
      case CN_SER_CTRL_PARITY:
        conf_set_int(conf, CONF_serparity, value);
        break;
      case CN_SER_CTRL_FLOW:
        conf_set_int(conf, CONF_serflow, value);
        break;
    }
}

static void cn_ser_ui_sync(dlgparam *dlg);

/*
 * cn: 销毁串口配置下拉框（切回网络协议、离开会话页或关窗时）。
 */
void cn_serial_ui_leave(void)
{
    int i;

    for (i = 0; i < CN_SER_CTRL_COUNT; i++) {
        if (cn_ser_combo[i]) {
            DestroyWindow(cn_ser_combo[i]);
            cn_ser_combo[i] = NULL;
        }
        if (cn_ser_label[i]) {
            DestroyWindow(cn_ser_label[i]);
            cn_ser_label[i] = NULL;
        }
    }
}

/*
 * cn: 把 Conf 里的当前值反映到下拉框（值不在预设表里时，波特率追加
 * 一项自定义值，避免顶部手填的奇数波特率在下拉框里显示空白）。
 */
static void cn_ser_ui_sync(dlgparam *dlg)
{
    Conf *conf = (Conf *)dlg->data;
    int i;

    if (!conf)
        return;

    for (i = 0; i < CN_SER_CTRL_COUNT; i++) {
        int value, j, sel = -1;

        if (!cn_ser_combo[i] || !IsWindow(cn_ser_combo[i]))
            continue;
        value = cn_serial_current_value(conf, i);
        for (j = 0; j < cn_ser_choice_count[i]; j++)
            if (cn_ser_choices[i][j].value == value) {
                sel = j;
                break;
            }
        if (sel < 0 && i == CN_SER_CTRL_BAUD) {
            char buf[16];
            wchar_t *w;
            sprintf(buf, "%d", value);
            w = dup_mb_to_wc(CP_UTF8, buf);
            sel = (int)SendMessageW(cn_ser_combo[i], CB_ADDSTRING, 0,
                                    (LPARAM)w);
            sfree(w);
        }
        SendMessageW(cn_ser_combo[i], CB_SETCURSEL, (WPARAM)sel, 0);
    }
}

/*
 * cn: 串口配置行的纵向锚点：第一行对齐右侧列表顶部的「清空↑」，
 * 最后一行对齐列表底部的「删除」（位置由 dialog.c 的
 * cn_style_snapshot_buttons 钉好后再调 cn_serial_ui_reposition 重排）。
 * 中会话配置框里没有这些按钮时，退回在列表矩形内均分。
 */
static void cn_ser_ui_anchors(struct sessionsaver_data *ssd, dlgparam *dlg,
                              const RECT *lr, int *first_cy, int *step)
{
    HWND dlgwnd = (HWND)dlg_get_platform_window(dlg);
    HWND hnew = NULL, hreset = NULL, hdel = NULL;
    HWND htop, hbottom;
    RECT rt, rb;

    if (dlgwnd && ssd->newfolderbutton) {
        int b = dlg_get_ctrl_base_id(dlg, ssd->newfolderbutton);
        if (b >= 0)
            hnew = GetDlgItem(dlgwnd, b);
    }
    if (dlgwnd && ssd->resetbutton) {
        int b = dlg_get_ctrl_base_id(dlg, ssd->resetbutton);
        if (b >= 0)
            hreset = GetDlgItem(dlgwnd, b);
    }
    if (dlgwnd && ssd->delbutton) {
        int b = dlg_get_ctrl_base_id(dlg, ssd->delbutton);
        if (b >= 0)
            hdel = GetDlgItem(dlgwnd, b);
    }

    /* 顶部是「清空↑」，底部是「删除」（无删除时退回新目录）。 */
    htop = hreset ? hreset : hnew;
    hbottom = hdel ? hdel : hnew;

    if (htop && hbottom && GetWindowRect(htop, &rt) &&
        GetWindowRect(hbottom, &rb)) {
        MapWindowPoints(NULL, dlgwnd, (POINT *)&rt, 2);
        MapWindowPoints(NULL, dlgwnd, (POINT *)&rb, 2);
        *first_cy = (rt.top + rt.bottom) / 2;
        *step = ((rb.top + rb.bottom) / 2 - *first_cy) /
            (CN_SER_CTRL_COUNT - 1);
    } else {
        *first_cy = lr->top + 14;
        *step = ((lr->bottom - 14) - *first_cy) / (CN_SER_CTRL_COUNT - 1);
    }
    /* 布局尚未终态时不要挤成一团。 */
    if (*step < 20)
        *step = 20;
}

static void cn_ser_ui_layout(struct sessionsaver_data *ssd, dlgparam *dlg)
{
    HWND dlgwnd = (HWND)dlg_get_platform_window(dlg);
    HWND listwnd;
    RECT lr;
    int base, first_cy, step, i;

    if (!ssd || !dlgwnd || !cn_ser_combo[0] || !IsWindow(cn_ser_combo[0]))
        return;
    base = ssd->listbox ? dlg_get_ctrl_base_id(dlg, ssd->listbox) : -1;
    if (base < 0)
        return;
    listwnd = GetDlgItem(dlgwnd, base + 1);
    if (!listwnd || !GetWindowRect(listwnd, &lr))
        return;
    MapWindowPoints(NULL, dlgwnd, (POINT *)&lr, 2);

    cn_ser_ui_anchors(ssd, dlg, &lr, &first_cy, &step);

    for (i = 0; i < CN_SER_CTRL_COUNT; i++) {
        int cy = first_cy + i * step;
        RECT r;

        if (cn_ser_label[i] && IsWindow(cn_ser_label[i]) &&
            GetWindowRect(cn_ser_label[i], &r)) {
            MapWindowPoints(NULL, dlgwnd, (POINT *)&r, 2);
            SetWindowPos(cn_ser_label[i], NULL, r.left,
                         cy - (r.bottom - r.top) / 2, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (cn_ser_combo[i] && IsWindow(cn_ser_combo[i]) &&
            GetWindowRect(cn_ser_combo[i], &r)) {
            MapWindowPoints(NULL, dlgwnd, (POINT *)&r, 2);
            SetWindowPos(cn_ser_combo[i], NULL, r.left,
                         cy - (r.bottom - r.top) / 2, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
}

/*
 * cn: dialog.c 把右侧按钮钉到终态后调本函数重排下拉框。
 */
void cn_serial_ui_reposition(dlgparam *dlg)
{
    cn_ser_ui_layout(cn_session_ssd, dlg);
}

/*
 * cn: 在隐藏的历史列表框区域上创建 5 行「标签 + 下拉框」。
 *
 * 这些是原生 ComboBox，不属于 ctrlbox 布局体系（布局高度仍是原列表框
 * 的高度），因此按列表框的实际矩形手动摆放；创建后随页面切换销毁，
 * 离开会话页时由 dialog.c 调 cn_serial_ui_leave() 收走。
 */
static void cn_ser_ui_create(struct sessionsaver_data *ssd, dlgparam *dlg)
{
    HWND dlgwnd = (HWND)dlg_get_platform_window(dlg);
    HWND listwnd;
    RECT lr;
    HFONT font;
    TEXTMETRICW tm;
    int label_h = 22;
    int base, i;

    if (cn_ser_combo[0] && IsWindow(cn_ser_combo[0]) &&
        cn_ser_label[0] && IsWindow(cn_ser_label[0]))
        return;                   /* 已经建好 */
    /* 上个对话框关掉后遗留的句柄在这里一并清掉。 */
    cn_serial_ui_leave();
    if (!ssd || !ssd->listbox || !dlgwnd)
        return;
    base = dlg_get_ctrl_base_id(dlg, ssd->listbox);
    if (base < 0)
        return;
    listwnd = GetDlgItem(dlgwnd, base + 1);
    if (!listwnd || !GetWindowRect(listwnd, &lr))
        return;
    MapWindowPoints(NULL, dlgwnd, (POINT *)&lr, 2);

    /*
     * 字体优先用对话框自己的字体（与其余控件一致、行高正常）；列表是
     * 自绘大字号，直接拿它的字体做标签会把文字截掉半截。
     */
    font = (HFONT)SendMessageW(dlgwnd, WM_GETFONT, 0, 0);
    if (!font)
        font = (HFONT)SendMessageW(listwnd, WM_GETFONT, 0, 0);
    if (!font)
        font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    {
        HDC hdc = GetDC(dlgwnd);
        HFONT old = (HFONT)SelectObject(hdc, font);
        if (GetTextMetricsW(hdc, &tm))
            label_h = tm.tmHeight + 6;
        SelectObject(hdc, old);
        ReleaseDC(dlgwnd, hdc);
    }

    for (i = 0; i < CN_SER_CTRL_COUNT; i++) {
        int combo_w = 150;
        int label_w = (lr.right - lr.left) - combo_w - 24;
        wchar_t *wlabel = dup_mb_to_wc(CP_UTF8, cn_ser_row_label[i]);
        int j;

        if (label_w < 40)
            label_w = 40;

        cn_ser_label[i] = CreateWindowExW(
            0, L"STATIC", wlabel,
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
            lr.left + 8, lr.top, label_w, label_h,
            dlgwnd, (HMENU)(INT_PTR)(CN_SER_CTRL_ID_BASE + 100 + i),
            GetModuleHandle(NULL), NULL);
        sfree(wlabel);

        cn_ser_combo[i] = CreateWindowExW(
            0, L"COMBOBOX", NULL,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
            CBS_DROPDOWNLIST,
            lr.right - combo_w - 8, lr.top,
            combo_w, 240,
            dlgwnd, (HMENU)(INT_PTR)(CN_SER_CTRL_ID_BASE + i),
            GetModuleHandle(NULL), NULL);

        if (cn_ser_label[i])
            SendMessageW(cn_ser_label[i], WM_SETFONT, (WPARAM)font, TRUE);
        if (!cn_ser_combo[i])
            continue;
        SendMessageW(cn_ser_combo[i], WM_SETFONT, (WPARAM)font, TRUE);
        for (j = 0; j < cn_ser_choice_count[i]; j++) {
            wchar_t *w = dup_mb_to_wc(CP_UTF8, cn_ser_choices[i][j].label);
            SendMessageW(cn_ser_combo[i], CB_ADDSTRING, 0, (LPARAM)w);
            sfree(w);
        }
    }

    cn_ser_ui_layout(ssd, dlg);
    cn_ser_ui_sync(dlg);
}

/*
 * cn: dialog.c 在 WM_COMMAND 里转发串口配置下拉框的通知。
 * 返回 true 表示这条通知已认领。
 */
bool cn_serial_ui_command(dlgparam *dp, WPARAM wparam, LPARAM lparam)
{
    int id = (int)LOWORD(wparam);
    int code = HIWORD(wparam);
    int i, sel;
    Conf *conf;

    (void)lparam;
    if (!dp || id < CN_SER_CTRL_ID_BASE ||
        id >= CN_SER_CTRL_ID_BASE + CN_SER_CTRL_COUNT)
        return false;
    i = id - CN_SER_CTRL_ID_BASE;
    if (code != CBN_SELCHANGE || !cn_ser_combo[i] ||
        !IsWindow(cn_ser_combo[i]))
        return true;
    sel = (int)SendMessageW(cn_ser_combo[i], CB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= cn_ser_choice_count[i])
        return true;

    conf = (Conf *)dp->data;
    if (!conf)
        return true;
    cn_serial_set_value(conf, i, cn_ser_choices[i][sel].value);

    /*
     * 波特率与顶部「波特率(P)」框是同一项：刷新顶部框（它的刷新可能
     * 把值规整回来），再把最终值同步回这里。
     */
    if (i == CN_SER_CTRL_BAUD && cn_session_ssd && cn_session_ssd->portbox) {
        dlg_refresh(cn_session_ssd->portbox, dp);
        cn_ser_ui_sync(dp);
    }

    /* 改动即时反映到「保存」按钮的脏状态与改动清单。 */
    dlg_update_apply_buttons(dp);
    return true;
}

static void refresh_history(struct sessionsaver_data *ssd, dlgparam *dlg,
                            int want_id)
{
    int i, f, row = 0, sel_row = -1;
    int keep = want_id;
    char *text;
    Conf *conf = (Conf *)dlg->data;

    /*
     * cn: 串口模式下列表框被隐藏，由 5 个下拉框代替（2026-12-07）。
     * 清空隐藏的列表，避免右侧「删除」等按钮误作用于旧的历史条目；
     * 再把 Conf 当前值同步进下拉框。切回 SSH / Telnet 时走下面原有的
     * 历史视图，自然复原。
     */
    if (conf_get_int(conf, CONF_protocol) == PROT_SERIAL) {
        dlg_update_start(ssd->listbox, dlg);
        dlg_listbox_clear(ssd->listbox, dlg);
        dlg_update_done(ssd->listbox, dlg);
        cn_ser_ui_sync(dlg);
        return;
    }

    /*
     * 重建会清空选中态。默认把重建前选中的那一行选回去 —— 归类操作
     * 必然触发整表重建，选中态跟着消失的话，用户移完一条就找不到刚
     * 才那条了。
     */
    if (keep == CN_NO_SELECT) {
        int cur = dlg_listbox_index(ssd->listbox, dlg);
        if (cur >= 0)
            keep = dlg_listbox_getid(ssd->listbox, dlg, cur);
    }

    if (!ssd->history_loaded) {
        free_recent_conns(ssd->history, ssd->nhistory);
        ssd->history = get_recent_conns(&ssd->nhistory);
        free_recent_folders(ssd->folders, ssd->nfolders);
        ssd->folders = get_recent_folders(&ssd->nfolders);
        ssd->history_loaded = true;
    }

    /*
     * 当前目录可能刚被删掉或改了名（右键菜单、别处手改注册表），这时
     * 待在里头只会看见一个空列表。退回根层。
     */
    if (ssd->cur_folder[0] && cn_folder_index(ssd, ssd->cur_folder) < 0)
        ssd->cur_folder[0] = '\0';

    dlg_update_start(ssd->listbox, dlg);
    dlg_listbox_clear(ssd->listbox, dlg);

    if (ssd->cur_folder[0]) {
        /*
         * 目录内视图：首行是返回行，左列「..」（跟资源管理器一致），
         * 右列写「返回」。
         *
         * 右列原本显示当前目录名，但那一列是给端口号用的窄列，用户
         * 自己的目录名（「新目录」这类三个字）塞进去会被压成一条缝，
         * 字挤在一起完全看不清。这行本来就只需要表达「点我回去」，
         * 不需要重复目录名 —— 用户刚双击进来，心里清楚在哪一层。
         */
        text = dupstr("..\t返回");
        dlg_listbox_addwithid(ssd->listbox, dlg, text, CN_PARENT_ID);
        if (keep == CN_PARENT_ID && sel_row < 0)
            sel_row = row;
        row++;
        sfree(text);

        for (i = 0; i < ssd->nhistory; i++) {
            if (!ssd->history[i].folder ||
                strcmp(ssd->history[i].folder, ssd->cur_folder))
                continue;
            /* cn: 过滤词生效时只列匹配的会话。 */
            if (!cn_recent_matches(&ssd->history[i], ssd->cn_filter))
                continue;
            text = recent_entry_text(&ssd->history[i]);
            dlg_listbox_addwithid(ssd->listbox, dlg, text, i);
            if (i == keep && sel_row < 0)
                sel_row = row;
            row++;
            sfree(text);
        }
    } else {
        /* 根层视图：目录行在前，未归类会话在后。 */
        for (f = 0; f < ssd->nfolders; f++) {
            int n_in = 0;
            if (ssd->cn_filter && *ssd->cn_filter) {
                /* 过滤词生效：目录内无命中条目的整个目录行不显示。 */
                int k;
                for (k = 0; k < ssd->nhistory; k++)
                    if (ssd->history[k].folder &&
                        !strcmp(ssd->history[k].folder, ssd->folders[f]) &&
                        cn_recent_matches(&ssd->history[k], ssd->cn_filter))
                        n_in++;
                if (n_in == 0)
                    continue;
            }
            text = recent_folder_row_text(ssd, f);
            dlg_listbox_addwithid(ssd->listbox, dlg, text, CN_FOLDER_ID(f));
            if (CN_FOLDER_ID(f) == keep && sel_row < 0)
                sel_row = row;
            row++;
            sfree(text);
        }

        /*
         * 未归类的会话挂在最后。归属指向一个已不存在的目录时也落到这里
         * —— 注册表被手改过、或旧版本留下的悬空归属，不能让条目彻底消失。
         */
        for (i = 0; i < ssd->nhistory; i++) {
            if (cn_folder_index(ssd, ssd->history[i].folder) >= 0)
                continue;
            /* cn: 过滤词生效时只列匹配的会话。 */
            if (!cn_recent_matches(&ssd->history[i], ssd->cn_filter))
                continue;
            text = recent_entry_text(&ssd->history[i]);
            dlg_listbox_addwithid(ssd->listbox, dlg, text, i);
            if (i == keep && sel_row < 0)
                sel_row = row;
            row++;
            sfree(text);
        }
    }

    dlg_update_done(ssd->listbox, dlg);

    if (sel_row >= 0)
        dlg_listbox_select(ssd->listbox, dlg, sel_row);
}

/*
 * cn: 会话历史过滤 —— 主机名输入框的内容作为子串，匹配条目的真实
 * host 或显示别名 label（两者任一命中即可）。端口不参与。
 *
 * 用大小写不敏感匹配：host 是域名时用户输入大小写都可能。
 * 过滤词为 NULL / 空串时一律命中（不过滤）。
 */
static bool cn_recent_matches(const struct recent_conn *rc,
                              const char *filter)
{
    const char *fields[2];
    int i;

    if (!filter || !*filter)
        return true;
    fields[0] = rc->host;
    fields[1] = (rc->label && rc->label[0]) ? rc->label : NULL;
    for (i = 0; i < 2; i++) {
        const char *s;
        if (!fields[i] || !*fields[i])
            continue;
        /* ASCII 大小写不敏感子串匹配；中文按 UTF-8 字节直接匹配。 */
        for (s = fields[i]; *s; s++) {
            const char *p = s, *q = filter;
            while (*p && *q) {
                char a = *p, b = *q;
                if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
                if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
                if (a != b) break;
                p++; q++;
            }
            if (!*q)
                return true;
        }
    }
    return false;
}

/*
 * cn: 给会话页那几个按钮挂属性标记，供 dialog.c 的定位函数按属性找。
 *
 * 用属性而不是按文字找：控件是 ANSI 创建的，GetWindowText 回来的是系统
 * 代码页字节，与源码里的 UTF-8 字面量未必对得上，按文字匹配会静默失效。
 */
static void cn_tag_session_buttons(struct sessionsaver_data *ssd,
                                   dlgparam *dlg)
{
    static const struct { int which; const char *prop; } tags[] = {
        { 0, "cn_btn_newfolder" },
        { 1, "cn_btn_delete" },
        { 2, "cn_btn_reset" },
        { 7, "cn_btn_init" },
        { 3, "cn_btn_log" },
        { 5, "cn_btn_savesession" },
        /*
         * cn: 「连接 / 应用」按钮也打标记。自动化测试要能可靠地点到它
         * ——它是 isdefault，按文本找又会撞上 ANSI 控件取文本的老问题。
         */
        { 4, "cn_btn_ok" },
        /*
         * cn: 「文件传输」按钮也打标记。sftpwin.c 打开传输窗口时按这个
         * 属性找转圈锚点 —— 操作期间按钮文案会变成「停止」，按文字找
         * 会当场失联，转圈静默不显示（2026-12-04）。
         */
        { 6, "cn_btn_xfer" },
    };
    HWND dlgwnd = (HWND)dlg_get_platform_window(dlg);
    size_t k;

    if (!dlgwnd)
        return;
    for (k = 0; k < lenof(tags); k++) {
        dlgcontrol *ctrl = NULL;
        HWND h;
        int base;

        switch (tags[k].which) {
          case 0: ctrl = ssd->newfolderbutton; break;
          case 1: ctrl = ssd->delbutton; break;
          case 2: ctrl = ssd->resetbutton; break;
          case 7: ctrl = ssd->initbutton; break;
          case 3: ctrl = ssd->logbutton; break;
          case 5: ctrl = ssd->savebutton2; break;
          case 4: ctrl = ssd->okbutton; break;
          case 6: ctrl = ssd->xferbutton; break;
        }
        if (!ctrl)
            continue;
        base = dlg_get_ctrl_base_id(dlg, ctrl);
        if (base <= 0)
            continue;
        h = GetDlgItem(dlgwnd, base);
        if (h)
            SetProp(h, tags[k].prop, (HANDLE)1);
    }
}

/*
 * cn: 取历史列表控件本身的 HWND。
 *
 * 列表控件的窗口 ID 是 base_id + 1：base_id 那个位置是控件自带的
 * STATIC 标题（见 controls.c 的 listbox()，它按 sid / lid 两个 ID 分别
 * 建标题和列表）。用 base_id 去 GetDlgItem 拿到的是标题，不是列表。
 */
static HWND cn_list_hwnd(struct sessionsaver_data *ssd, dlgparam *dlg)
{
    HWND dlgwnd = (HWND)dlg_get_platform_window(dlg);
    int base;

    if (!dlgwnd || !ssd->listbox)
        return NULL;
    base = dlg_get_ctrl_base_id(dlg, ssd->listbox);
    if (base <= 0)
        return NULL;
    return GetDlgItem(dlgwnd, base + 1);
}

/*
 * cn: 按列表项 id 找行号（找不到返回 -1）。
 *
 * 目录行的 id 是 CN_FOLDER_ID(下标)、会话行的 id 是 history 下标，两者
 * 都是「按 id 认行」而不是「按行号认行」—— 行号会随视图切换而变。
 */
static int cn_row_of_id(struct sessionsaver_data *ssd, dlgparam *dlg, int id)
{
    HWND lb = cn_list_hwnd(ssd, dlg);
    int n, i;

    if (!lb)
        return -1;
    n = (int)SendMessage(lb, LB_GETCOUNT, 0, 0);
    for (i = 0; i < n; i++) {
        if ((int)SendMessage(lb, LB_GETITEMDATA, i, 0) == id)
            return i;
    }
    return -1;
}

/* 新建一个目录并立刻进入改名。取消则保留默认名（需求：不改就用默认名）。 */
static void cn_new_folder(struct sessionsaver_data *ssd, dlgparam *dlg)
{
    char name[CN_FOLDER_NAME_MAX];
    char edited[CN_FOLDER_NAME_MAX];
    int n = 1, f, row;

    /* 默认名「新目录」，重名就往上加序号。 */
    for (;;) {
        if (n == 1)
            snprintf(name, sizeof(name), "新目录");
        else
            snprintf(name, sizeof(name), "新目录 %d", n);
        if (cn_folder_index(ssd, name) < 0)
            break;
        if (++n > 999)
            return;
    }

    if (!add_recent_folder(name)) {
        dlg_error_msg(dlg, "目录数量已达上限（20 个），请先删除不用的目录。");
        return;
    }

    /*
     * 目录只做一级，新目录总是落在根层。正待在别的目录里时先退出去，
     * 否则建完了却在列表上看不见它，只剩一个「按钮没反应」的观感。
     */
    ssd->cur_folder[0] = '\0';
    cn_history_invalidate(ssd);
    refresh_history(ssd, dlg, CN_NO_SELECT);

    /*
     * 下标要等重建之后才算得准：refresh 之前 ssd->folders 还是旧列表，
     * 里面根本没有刚建的这个目录。就地编辑框得落在它那一行上。
     */
    f = cn_folder_index(ssd, name);
    row = (f >= 0) ? cn_row_of_id(ssd, dlg, CN_FOLDER_ID(f)) : -1;
    if (row >= 0)
        dlg_listbox_select(ssd->listbox, dlg, row);

    snprintf(edited, sizeof(edited), "%s", name);
    /*
     * 就地改名：编辑框直接浮在刚建好的那一行上，改完回车即生效，ESC
     * 保留默认名。清空名字再回车 = 不要这个目录。
     */
    if (cn_inline_edit(cn_list_hwnd(ssd, dlg), row,
                       edited, sizeof(edited))) {
        if (!edited[0])
            del_recent_folder(name);      /* 清空名字 = 不要这个目录 */
        else if (strcmp(edited, name))
            rename_recent_folder(name, edited);
        cn_history_invalidate(ssd);
        refresh_history(ssd, dlg, CN_NO_SELECT);
    }
}

/*
 * cn: 会话列表的右键菜单。
 *
 * listbox 的默认过程会把 WM_RBUTTONUP 转成发给父窗的 WM_CONTEXTMENU，
 * 父窗（配置框）不认这条消息，转过去只会多一声系统蜂鸣；所以在这里
 * 自己弹菜单并把消息吃掉。
 *
 * 目录只做一级，所以「移入」的子菜单里不会出现目录下的目录；删除目录
 * 只清会话的归属、不删会话本身，因此不弹二次确认。
 */
/*
 * cn: 对指定行执行「重命名」（目录名或会话显示名）。
 * 右键菜单和 F2 快捷键共用同一套逻辑，保证两种入口行为一致。
 */
static void cn_rename_row(struct sessionsaver_data *ssd, dlgparam *dlg,
                          HWND hwnd, int row)
{
    int id = (int)SendMessage(hwnd, LB_GETITEMDATA, row, 0);

    if (CN_IS_FOLDER_ID(id)) {
        int fidx = CN_FOLDER_OF_ID(id);
        char name[CN_FOLDER_NAME_MAX];
        if (fidx < 0 || fidx >= ssd->nfolders)
            return;
        snprintf(name, sizeof(name), "%s", ssd->folders[fidx]);
        if (cn_inline_edit(hwnd, row, name, sizeof(name))) {
            if (!name[0]) {
                del_recent_folder(ssd->folders[fidx]);
            } else if (strcmp(name, ssd->folders[fidx]) &&
                       rename_recent_folder(ssd->folders[fidx], name)) {
                /* 正待在这个目录里改名时同步 cur_folder，否则重建会踢回根层。 */
                if (!strcmp(ssd->cur_folder, ssd->folders[fidx]))
                    snprintf(ssd->cur_folder, sizeof(ssd->cur_folder),
                             "%s", name);
            }
        }
        cn_history_invalidate(ssd);
        refresh_history(ssd, dlg, CN_NO_SELECT);
        return;
    }

    if (id < 0 || id >= ssd->nhistory)
        return;
    {
        /*
         * 改的只是显示名：host / port / username 一个都不动，双击回填
         * 和真正连过去的地址保持原样。留空即恢复显示真实主机名。
         */
        char name[CN_FOLDER_NAME_MAX];
        const char *cur = ssd->history[id].label;
        snprintf(name, sizeof(name), "%s",
                 (cur && cur[0]) ? cur : ssd->history[id].host);
        if (cn_inline_edit(hwnd, row, name, sizeof(name))) {
            /* 含分列符的名字会把列表画乱，宁可整条忽略。 */
            if (!strpbrk(name, "\t\r\n"))
                set_recent_conn_label(ssd->history[id].host,
                                      ssd->history[id].port,
                                      ssd->history[id].username, name);
        }
        cn_history_invalidate(ssd);
        refresh_history(ssd, dlg, id);
    }
}

static void cn_show_list_menu(struct sessionsaver_data *ssd, dlgparam *dlg,
                              HWND hwnd, int sx, int sy, int row)
{
    int id, fidx, cmd;

    if (row < 0)
        return;                     /* 空白处右键：没有作用对象 */

    id = (int)SendMessage(hwnd, LB_GETITEMDATA, row, 0);

    if (CN_IS_FOLDER_ID(id)) {
        fidx = CN_FOLDER_OF_ID(id);
        if (fidx < 0 || fidx >= ssd->nfolders)
            return;
        cmd = cn_session_list_menu(hwnd, sx, sy, true, false, NULL, 0);
        if (cmd == CN_SESS_MENU_OPEN) {
            snprintf(ssd->cur_folder, sizeof(ssd->cur_folder), "%s",
                     ssd->folders[fidx]);
            refresh_history(ssd, dlg, CN_PARENT_ID);
        } else if (cmd == CN_SESS_MENU_RENAME) {
            cn_rename_row(ssd, dlg, hwnd, row);
        } else if (cmd == CN_SESS_MENU_DELETE) {
            del_recent_folder(ssd->folders[fidx]);
            cn_history_invalidate(ssd);
            refresh_history(ssd, dlg, CN_NO_SELECT);
        }
        return;
    }

    if (id < 0 || id >= ssd->nhistory)
        return;

    cmd = cn_session_list_menu(hwnd, sx, sy, false,
                               ssd->history[id].folder &&
                               ssd->history[id].folder[0],
                               ssd->folders, ssd->nfolders);
    if (cmd == CN_SESS_MENU_RENAME) {
        cn_rename_row(ssd, dlg, hwnd, row);
    } else if (cmd == CN_SESS_MENU_MOVE_OUT) {
        set_recent_conn_folder(ssd->history[id].host,
                               ssd->history[id].port,
                               ssd->history[id].username, "");
        cn_history_invalidate(ssd);
        refresh_history(ssd, dlg, id);
    } else if (cmd >= CN_SESS_MENU_MOVE_BASE &&
               cmd - CN_SESS_MENU_MOVE_BASE < ssd->nfolders) {
        int f = cmd - CN_SESS_MENU_MOVE_BASE;
        set_recent_conn_folder(ssd->history[id].host,
                               ssd->history[id].port,
                               ssd->history[id].username,
                               ssd->folders[f]);
        cn_history_invalidate(ssd);
        /*
         * 移进去之后这条会话就离开当前视图了：根层不显示归类过的，
         * 目录内不显示别的目录的。选中落到目标目录行上，顺手让用户
         * 看见它的条目数涨了一个，否则会以为移丢了。
         */
        refresh_history(ssd, dlg,
                        ssd->cur_folder[0] ? CN_NO_SELECT : CN_FOLDER_ID(f));
    }
}

static LRESULT CALLBACK cn_list_wndproc(HWND hwnd, UINT msg,
                                        WPARAM wparam, LPARAM lparam)
{
    struct sessionsaver_data *ssd =
        (struct sessionsaver_data *)GetProp(hwnd, "cn_ssd");
    dlgparam *dlg = (dlgparam *)GetProp(hwnd, "cn_dlg");
    WNDPROC oldproc = (WNDPROC)GetProp(hwnd, "cn_oldproc");

    if (ssd && dlg && msg == WM_RBUTTONUP) {
        POINT pt, cp;
        LRESULT hit;
        int row;

        GetCursorPos(&pt);
        cp = pt;
        ScreenToClient(hwnd, &cp);
        hit = SendMessage(hwnd, LB_ITEMFROMPOINT, 0,
                          MAKELPARAM(cp.x, cp.y));
        row = HIWORD(hit) ? -1 : (int)LOWORD(hit);
        if (row >= 0) {
            /* 右键点到哪一行就作用于哪一行，先把它选上。 */
            SendMessage(hwnd, LB_SETCURSEL, row, 0);
            cn_show_list_menu(ssd, dlg, hwnd, pt.x, pt.y, row);
            return 0;
        }
    }

    /*
     * cn: F2 触发就地重命名（对齐资源管理器）。
     * 取当前选中行；没有选中就什么都不做。拦下消息，不让对话框把它
     * 当成快捷键处理。
     */
    if (ssd && dlg && msg == WM_KEYDOWN && wparam == VK_F2) {
        int row = (int)SendMessage(hwnd, LB_GETCURSEL, 0, 0);
        if (row >= 0)
            cn_rename_row(ssd, dlg, hwnd, row);
        return 0;
    }

    /*
     * cn: 双击目录行 = 进入目录，双击「..」行 = 退回根层。
     *
     * 这条消息必须自己接住：listbox 的默认过程会把它变成 LBN_DBLCLK
     * 通知发给父窗，而配置框不认这条通知，双击就只剩「选了两次」的
     * 效果 —— 看起来就是怎么点都进不去目录。会话行不拦，双击仍然
     * 落回默认的选中/回填行为。
     */
    if (ssd && dlg && msg == WM_LBUTTONDBLCLK) {
        POINT cp;
        LRESULT hit;
        int row, id, f;

        cp.x = (short)LOWORD(lparam);
        cp.y = (short)HIWORD(lparam);
        hit = SendMessage(hwnd, LB_ITEMFROMPOINT, 0,
                          MAKELPARAM(cp.x, cp.y));
        row = HIWORD(hit) ? -1 : (int)LOWORD(hit);
        if (row >= 0) {
            id = (int)SendMessage(hwnd, LB_GETITEMDATA, row, 0);
            if (CN_IS_FOLDER_ID(id)) {
                f = CN_FOLDER_OF_ID(id);
                if (f >= 0 && f < ssd->nfolders) {
                    snprintf(ssd->cur_folder, sizeof(ssd->cur_folder),
                             "%s", ssd->folders[f]);
                    /*
                     * 进去之后选中「..」那一行：别顺手把目录里第一条
                     * 会话选上，否则上方的回填框会莫名多出一个主机名。
                     */
                    refresh_history(ssd, dlg, CN_PARENT_ID);
                    return 0;
                }
            } else if (id == CN_PARENT_ID) {
                /* 退回根层，并把刚离开的那个目录选上，一眼看得出从哪回来。 */
                char back[CN_FOLDER_NAME_MAX];
                snprintf(back, sizeof(back), "%s", ssd->cur_folder);
                ssd->cur_folder[0] = '\0';
                f = cn_folder_index(ssd, back);
                refresh_history(ssd, dlg,
                                f >= 0 ? CN_FOLDER_ID(f) : CN_NO_SELECT);
                return 0;
            }
        }
    }

    if (oldproc)
        return CallWindowProcW(oldproc, hwnd, msg, wparam, lparam);
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

/* 把右键子类挂到历史列表上（幂等，重复调用不会叠罗汉）。 */
static void cn_hook_list_menu(struct sessionsaver_data *ssd, dlgparam *dlg)
{
    HWND dlgwnd = (HWND)dlg_get_platform_window(dlg);
    int base;
    HWND hwnd;
    LONG_PTR old;

    if (!dlgwnd || !ssd->listbox)
        return;
    base = dlg_get_ctrl_base_id(dlg, ssd->listbox);
    if (base <= 0)
        return;
    /*
     * 列表控件的窗口 ID 是 base_id + 1：base_id 那个位置是控件自带
     * 的 STATIC 标题（见 controls.c 的 listbox()，它按 sid / lid 两个
     * ID 分别建标题和列表）。用 base_id 去 GetDlgItem 拿到的是标题，
     * 拿不到列表本身。
     */
    hwnd = GetDlgItem(dlgwnd, base + 1);
    if (!hwnd || GetProp(hwnd, "cn_ssd"))
        return;                     /* 没控件，或已经挂过 */

    /*
     * ssd 与 dlg 存属性而不是 GWLP_USERDATA：listbox 会被 comctl32 内部
     * 用过 GWLP_USERDATA，写进去可能被覆盖。属性名归我们自己，不会撞。
     */
    SetProp(hwnd, "cn_ssd", (HANDLE)ssd);
    SetProp(hwnd, "cn_dlg", (HANDLE)dlg);
    /*
     * 必须用 W 版：SetWindowLongPtrA 设置 GWLP_WNDPROC 时会把窗口的
     * Unicode 标志清掉，控件随即按 ANSI 解释字符串，用户取的目录名
     * 这类 GBK 之外的字符就会被降级成「?」。配套的
     * CallWindowProcW 同理，A 版会在转交前把字符串消息降级。
     */
    old = SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)cn_list_wndproc);
    SetProp(hwnd, "cn_oldproc", (HANDLE)old);
}

/*
 * cn: 四个登录输入当前是否不是初始默认状态。点目录时只有真有值才清空，
 * 避免在本来就空的表单上反复刷新控件。
 */
static bool cn_login_fields_dirty(Conf *conf)
{
    /* username 是 STR_AMBI，必须走 _ambi 读取，conf_get_str 会断言。 */
    const char *username = conf_get_str_ambi(conf, CONF_username, NULL);

    if (username && *username)
        return true;
    if (cmdline_have_password())
        return true;

    if (conf_get_int(conf, CONF_protocol) == PROT_SERIAL) {
        const char *serline = conf_get_str(conf, CONF_serline);
        return (serline && *serline) ||
            conf_get_int(conf, CONF_serspeed) != 9600;
    } else {
        const struct BackendVtable *vt =
            backend_vt_from_proto(conf_get_int(conf, CONF_protocol));
        const char *host = conf_get_str(conf, CONF_host);
        int defport = vt ? vt->default_port : 0;

        return (host && *host) || conf_get_int(conf, CONF_port) != defport;
    }
}

/*
 * Put the history entry selected in the list box into the host name
 * and port boxes above it, and keep the Conf in sync so「打开」can
 * use them. Entries with no recorded port leave the port box alone,
 * so the protocol default stays in force.
 *
 * The history is a list of network connections. Under the serial
 * backend the host box is the serial port picker and the port box is
 * the baud rate, so an entry must not be poured into either of them.
 */
static void select_history_entry(struct sessionsaver_data *ssd,
                                 dlgparam *dlg, Conf *conf)
{
    int i = dlg_listbox_index(ssd->listbox, dlg);
    int id = i >= 0 ? dlg_listbox_getid(ssd->listbox, dlg, i) : -2;
    int proto = conf_get_int(conf, CONF_protocol);

    /*
     * cn: 串口模式下历史列表框被隐藏，由「串口配置」下拉框代替；
     * 这里没有需要回填的会话条目。
     */
    if (proto == PROT_SERIAL)
        return;

    /*
     * cn: 选中目录行（含「..」返回行）时，把四个登录输入恢复初始默认
     * 状态（2026-12-07 主人要求）。目录不是可连接目标，留着上一条会话
     * 的主机/账号/密码只会让人浏览目录后误连到旧目标。
     */
    if (i >= 0 && (CN_IS_FOLDER_ID(id) || id == CN_PARENT_ID)) {
        if (cn_login_fields_dirty(conf)) {
            cn_history_refilling = true;
            cn_reset_login_fields(ssd, dlg, conf, proto);
            cn_history_refilling = false;
            refresh_session_buttons(ssd, dlg, conf);
        }
        return;
    }

    /*
     * cn: 回填全程屏蔽会话历史过滤联动 —— 选中历史条目是程序行为，
     * 不是用户改了输入框，不该激活筛选（否则刚选中的会话会被自己回填
     * 的完整 IP 过滤掉）。用户名/凭据是纯 Edit，WM_SETTEXT 会发
     * EN_CHANGE，必须靠这道闸门挡住。
     */
    cn_history_refilling = true;

    if (i >= 0 && ssd->hostbox) {
        if (id >= 0 && id < ssd->nhistory) {
            struct recent_conn *rc = &ssd->history[id];
            dlg_editbox_set(ssd->hostbox, dlg, rc->host);
            conf_set_str(conf, CONF_host, rc->host);
            if (rc->port > 0 && ssd->portbox) {
                char portbuf[16];
                sprintf(portbuf, "%d", rc->port);
                dlg_editbox_set(ssd->portbox, dlg, portbuf);
                conf_set_int(conf, CONF_port, rc->port);
            }
            /*
             * cn: 连接类型回填。旧条目 protocol 0 = 未记录，保持当前
             * 选择不动；Telnet 条目必须把连接类型切回去 —— 否则按
             * 默认的 SSH 去握手一台 Telnet 服务器，版本交换永远等不到
             * 响应，表现为「正在连接...」长时间挂死（2026-11-16 实测）。
             * CONF_protocol 是连接目标的一部分，与 host/port 同级。
             */
            if ((rc->protocol == PROT_TELNET || rc->protocol == PROT_SSH) &&
                ssd->protradio) {
                conf_set_int(conf, CONF_protocol, rc->protocol);
                dlg_refresh(ssd->protradio, dlg);
            }
            /*
             * 用户名与端口同构：条目里记了才回填（旧条目没有，用户名
             * 框保持不动）。列表文本不含用户名，显示层不受影响。
             */
            if (rc->username && rc->username[0] && ssd->userbox) {
                dlg_editbox_set(ssd->userbox, dlg, rc->username);
                conf_set_str(conf, CONF_username, rc->username);
            }
            /*
             * cn: 密码回填。条目里没记密码就清空 —— 绝不能沿用上一条
             * 会话留在 cmdline 槽位里的口令，那是拿别人的钥匙开锁。
             * 回填本身会触发 EN_CHANGE，用 refilling 标记挡掉，改由这
             * 里直接写槽位，保证「框里显示的」和「SSH/Telnet 会用的」
             * 是同一个值。
             */
            cn_passbox_refilling = true;
            if (ssd->passbox)
                dlg_editbox_set(ssd->passbox, dlg,
                                rc->password ? rc->password : "");
            cn_passbox_refilling = false;
            cmdline_set_password(rc->password && rc->password[0]
                                 ? rc->password : NULL);
            /* 这是程序回填，不是用户清空，别把记录里的密码当垃圾删了。 */
            cn_password_cleared_by_user = false;
            /*
             * cn: 「记录日志」默认关闭（2026-11-19 主人定）。
             *
             * 以前这里按 rc->logging 回填勾选，导致"这次勾过日志"被记住，
             * 下次加载历史会话时又自动勾上。日志本就是每次连接现决定的
             * 一次性意愿，不该跨连接延续 —— 现在一律不回填、不勾选。
             * 传 false 让 cn_set_log_request_from_history 清空意图槽位即可；
             * 位置仍须排在 host/port 回填之后（保持调用顺序不变）。
             */
            cn_set_log_request_from_history(conf, false);
            if (ssd->logbutton && dlg_get_ctrl_base_id(dlg, ssd->logbutton) >= 0)
                dlg_checkbox_set(ssd->logbutton, dlg,
                                 cn_session_logtype_request != 0);
            cn_session_buttons_changed(dlg, conf);
        }
    }
    cn_history_refilling = false;
}

/*
 * cn: Persist the "默认设置" session with the same protections as the
 * save button: the auto-fallback serial port is not baked in (H3),
 * and the connection targets (host/port/protocol) are written as the
 * pristine defaults. Used by the save button and by "保存并退出"
 * in the close prompt. Returns NULL on success, else the error text
 * (caller frees).
 */
char *cn_persist_default_settings(Conf *conf)
{
    /*
     * H3: the auto-fallback port must not be baked into the registry.
     * If a fallback happened and the user has not picked a port by
     * hand since, persist the originally saved value instead, then
     * restore the runtime value so that "Open" still uses the
     * substituted port.
     */
    char *runtime_port = NULL;
    if (serial_fallback_active && !serial_user_picked &&
        serial_fallback_original) {
        runtime_port = dupstr(conf_get_str(conf, CONF_serline));
        conf_set_str(conf, CONF_serline, serial_fallback_original);
    }
    /*
     * The host name, port and protocol are connection targets, not
     * settings: persist the pristine startup defaults (empty host,
     * SSH / 22) so that the next launch starts clean, then restore
     * what the user is currently editing so "Open" still works right
     * after saving.
     *
     * cn: 用户名同属连接目标 —— 连过某台设备后再点保存，不该把那台
     * 设备的用户名固化成全局默认，否则下一次打开配置框会预填别人的
     * 登录名（WinTitle=TEST 固化事故的同款机制）。凭据本来就不落盘，
     * 无需处理。
     */
    char *runtime_host = dupstr(conf_get_str(conf, CONF_host));
    /*
     * cn: CONF_username is STR_AMBI — conf_get_str() would trip its
     * value_type assertion (crash dialog on every save). Use the
     * ambi accessor; conf_set_str() below is fine for STR_AMBI.
     */
    bool cn_user_utf8;
    char *runtime_username =
        dupstr(conf_get_str_ambi(conf, CONF_username, &cn_user_utf8));
    /*
     * cn: 私钥文件与独立证书同属连接凭据，不固化进全局默认 ——
     * 保存时写成空，落盘后立刻还原运行值（同 host/username 机制）。
     */
    Filename *runtime_keyfile =
        filename_copy(conf_get_filename(conf, CONF_keyfile));
    Filename *runtime_cert =
        filename_copy(conf_get_filename(conf, CONF_detached_cert));
    int runtime_portnum = conf_get_int(conf, CONF_port);
    int runtime_proto = conf_get_int(conf, CONF_protocol);
    /*
     * cn: 串口参数（波特率 / 数据位 / 停止位 / 校验位 / 流控）从 2026-12-07
     * 起是真实持久配置，保存时按原值写入，不再像连接目标那样被置回默认。
     */
    /*
     * cn: 会话日志同样是「本次窗口的临时状态」，不落盘（2026-11-09）。
     *
     * 「日志」菜单里点「开始记录日志」会往窗口这份 Conf 写 logtype 与
     * logfilename —— 那是运行态注入，用户的本意绝不是「以后每次启动都
     * 记日志」。若不加处理，这里 save_settings 会把整份 Conf 原样写进
     * 注册表，LogType 和那个带时间戳的文件名就被固化成全局默认，下一次
     * 启动自动开始记录、还会往一个早就过时的文件名里追加。
     *
     * 处理办法与 host/username 完全一致：落盘时写成默认值，落盘后立刻
     * 还原运行值。这样「保存」不影响正在进行的日志，注册表也不会被污染。
     */
    int runtime_logtype = conf_get_int(conf, CONF_logtype);
    int runtime_logxfovr = conf_get_int(conf, CONF_logxfovr);
    Filename *runtime_logfile =
        filename_copy(conf_get_filename(conf, CONF_logfilename));
    conf_set_str(conf, CONF_host, "");
    conf_set_str(conf, CONF_username, "");
    Filename *cn_empty_fn = filename_from_str("");
    conf_set_filename(conf, CONF_keyfile, cn_empty_fn);
    conf_set_filename(conf, CONF_detached_cert, cn_empty_fn);
    conf_set_filename(conf, CONF_logfilename, cn_empty_fn);
    filename_free(cn_empty_fn);
    conf_set_int(conf, CONF_port, 22);
    conf_set_int(conf, CONF_protocol, PROT_SSH);
    conf_set_int(conf, CONF_logtype, LGTYP_NONE);
    conf_set_int(conf, CONF_logxfovr, LGXF_ASK);
    char *errmsg = save_settings("", conf);
    conf_set_str(conf, CONF_host, runtime_host);
    conf_set_str(conf, CONF_username, runtime_username);
    conf_set_filename(conf, CONF_keyfile, runtime_keyfile);
    conf_set_filename(conf, CONF_detached_cert, runtime_cert);
    conf_set_int(conf, CONF_port, runtime_portnum);
    conf_set_int(conf, CONF_protocol, runtime_proto);
    conf_set_int(conf, CONF_logtype, runtime_logtype);
    conf_set_int(conf, CONF_logxfovr, runtime_logxfovr);
    conf_set_filename(conf, CONF_logfilename, runtime_logfile);
    filename_free(runtime_logfile);
    sfree(runtime_host);
    sfree(runtime_username);
    filename_free(runtime_keyfile);
    filename_free(runtime_cert);
    if (runtime_port) {
        conf_set_str(conf, CONF_serline, runtime_port);
        sfree(runtime_port);
    }
    return errmsg;
}

/*
 * cn: 在配置框里按文字找按钮，返回它的屏幕矩形。
 *
 * 「连接」按钮的转圈锚点用。判据与 sftpwin.c 找「文件传输」按钮完全
 * 一致：枚举子窗口、取文字、子串匹配。用子串是为了兼容「连接(O)」
 * 这种带助记符后缀的写法。
 *
 * ⚠️ 这里直接收宽字符字面量，不做编码转换。早先版本用
 * dup_mb_to_wc(DEFAULT_CODEPAGE, ...) 转一道，而 DEFAULT_CODEPAGE 是
 * CP_ACP —— 在启用 UTF-8 代码页的系统上这条转换会失败，needle 变空，
 * 按钮永远找不到，转圈就完全不出现（2026-12-04 实测事故）。
 */
struct cn_find_btn_ctx {
    const wchar_t *needle;      /* 宽字符子串，如 L"连接" */
    RECT *out;
};

static BOOL CALLBACK cn_find_button_child(HWND hwnd, LPARAM lp)
{
    struct cn_find_btn_ctx *ctx = (struct cn_find_btn_ctx *)lp;
    wchar_t text[128], cls[64];

    if (!GetClassNameW(hwnd, cls, (int)lenof(cls)) || wcscmp(cls, L"Button"))
        return TRUE;
    if (!GetWindowTextW(hwnd, text, (int)lenof(text)))
        return TRUE;
    if (ctx->needle && wcsstr(text, ctx->needle)) {
        GetWindowRect(hwnd, ctx->out);
        return FALSE;               /* 找到了，停 */
    }
    return TRUE;
}

static bool cn_find_button_rect(dlgparam *dlg, const wchar_t *needle,
                                RECT *out)
{
    struct cn_find_btn_ctx ctx;

    if (!dlg || !dlg->hwnd)
        return false;
    ctx.needle = needle;
    ctx.out = out;
    /*
     * EnumChildWindows 在回调返回 FALSE（已找到、提前停）时返回 FALSE，
     * 与 sftpwin.c 里同一处坑一致 —— 判定要反着写。
     */
    return EnumChildWindows(dlg->hwnd, cn_find_button_child,
                            (LPARAM)&ctx) == 0;
}

/*
 * cn: 探测等待期间的消息泵回调 —— 让转圈转起来，并回报「是否点了停止」。
 *
 * 非阻塞 connect 轮询时每 30ms 调一次：把待处理消息派发掉，小转圈的
 * 定时器才会触发、重绘才跟得上。不做这个，探测期间界面连同转圈一起
 * 冻住，看起来像卡死。
 *
 * 返回值：true 表示用户在这期间点了「停止」。消息泵会把按钮点击派发
 * 进 sessionsaver_handler，那里看到操作在进行就置 cn_op_stop_requested，
 * 这里把它转达给探测循环。
 */
static bool cn_probe_pump_cb(void *ctx)
{
    CnLoading *ld = (CnLoading *)ctx;

    cn_loading_pump(ld, 0);
    return cn_op_stop_requested;
}

static void sessionsaver_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                 void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct sessionsaver_data *ssd =
        (struct sessionsaver_data *)ctrl->context.p;

    if (event == EVENT_REFRESH) {
        if (ctrl == ssd->listbox) {
            /*
             * 切页回来 / 首次显示会话页：强制重读一次注册表，外部改动
             * （别的进程新增会话）也能跟上。
             */
            cn_history_invalidate(ssd);
            refresh_history(ssd, dlg, CN_NO_SELECT);
        }
        /*
         * 按钮外观 / 显隐依赖协议与主机端口，任何一次面板刷新都重算
         * 一遍（切页回来时控件是新建的，状态必须重新施加）。
         */
        refresh_session_buttons(ssd, dlg, conf);
        /*
         * cn: 切页会销毁重建面板控件，所以按钮标记与列表右键子类也在
         * 这里补一次（两个函数都是幂等的，重复调用无副作用）。
         */
        cn_tag_session_buttons(ssd, dlg);
        cn_hook_list_menu(ssd, dlg);
    } else if (event == EVENT_SELCHANGE) {
        if (ctrl == ssd->listbox)
            select_history_entry(ssd, dlg, conf);
    } else if (event == EVENT_ACTION) {
        /*
         * cn: 操作进行中，两个按钮的含义必须分开认（2026-12-04 主人实测
         * 指出「点文件传输再点连接，没有任何弹窗」的 bug）：
         *
         *   正在跑的那个按钮  —— 文案已是红字「停止」，点它就是请求中断；
         *   另一个按钮        —— 只是视觉置灰（set_button_muted 走的是
         *                        自绘子类，并没有 EnableWindow 真禁用，
         *                        点下去照样派发到这儿），语义是「不能
         *                        另起一个操作」，所以不生效、并弹提示。
         *
         * 早先这里两个按钮一锅端地当停止处理，点另一个等于把正在跑的
         * 活儿悄悄掐掉，既没提示也没交代替换 —— 就是那个「没有弹窗」。
         */
        if (cn_op_kind != CN_OP_NONE &&
            (ctrl == ssd->okbutton || ctrl == ssd->xferbutton)) {
            dlgcontrol *active =
                (cn_op_kind == CN_OP_CONNECT) ? ssd->okbutton : ssd->xferbutton;

            if (ctrl == active) {
                /*
                 * cn: 两条链路各有自己的标志，按当前操作类型只置对应的
                 * 那个。连接侧没有 arm/disarm 这一层，若顺手把传输标志
                 * 置成 true 又没人清，下一次「文件传输」一进来检查点就
                 * 认为「已被停止」，窗口当场被判取消 —— 一个不相干的
                 * 残留标志把功能废掉。
                 */
                if (cn_op_kind == CN_OP_XFER)
                    cn_xfer_stop_request();
                else
                    cn_op_stop_requested = true;
            } else {
                /* 另一个功能：不并行，弹提示（主人需求五的口径）。 */
                dlg_error_msg(dlg, cn_op_kind == CN_OP_XFER
                              ? "传输窗口正在打开中。"
                              : "正在连接中，请稍候。");
            }
            return;
        }
        if (ctrl == ssd->listbox) {
            /* Double-clicking a history entry fills it in, too; it
             * deliberately does not start a connection. */
            select_history_entry(ssd, dlg, conf);
        } else if (ctrl == ssd->savebutton) {
            {
                /* 全局只保留「默认设置」一个保存目录：候选框里的地址
                 * 只是连接目标，不再被当成会话名建目录。 */
                /*
                 * Confirm with a list of what is about to be saved.
                 * The button is only clickable when dirty, so the
                 * list is never empty here.
                 */
                if (!dlg_confirm_save(dlg))
                    return;
                char *errmsg = cn_persist_default_settings(conf);
                if (errmsg) {
                    dlg_error_msg(dlg, errmsg);
                    sfree(errmsg);
                } else {
                    /* cn: no success popup — the save button going
                     * dark again is the visible confirmation. */
                    dlg_mark_clean(dlg);
                }
            }
        } else if (ssd->resetbutton && ctrl == ssd->resetbutton) {
            /*
             * cn: 「清空↑」—— 只把上方表单恢复到默认值，会话历史条目
             * 本身一概不碰（不删、不改、不清空）。
             *
             * 串口模式下重置的是「串口配置」：波特率 9600、8 数据位、
             * 1 停止位、无校验、无流控，并清空用户名/密码；连接类型保持
             * 串口不动。网络模式仍按原样复位成 SSH + 空主机名/端口 22，
             * 并取消历史列表选中。
             */
            if (conf_get_int(conf, CONF_protocol) == PROT_SERIAL) {
                cn_history_refilling = true;
                conf_set_int(conf, CONF_serspeed, 9600);
                conf_set_int(conf, CONF_serdatabits, 8);
                conf_set_int(conf, CONF_serstopbits, 2);
                conf_set_int(conf, CONF_serparity, SER_PAR_NONE);
                conf_set_int(conf, CONF_serflow, SER_FLOW_NONE);
                if (ssd->userbox)
                    dlg_editbox_set(ssd->userbox, dlg, "");
                conf_set_str(conf, CONF_username, "");
                cn_passbox_refilling = true;
                if (ssd->passbox)
                    dlg_editbox_set(ssd->passbox, dlg, "");
                cn_passbox_refilling = false;
                cmdline_set_password(NULL);
                cn_history_refilling = false;

                /* 顶部「波特率(P)」与列表里的波特率是同一项，一并刷新。 */
                if (ssd->portbox)
                    dlg_refresh(ssd->portbox, dlg);
                refresh_history(ssd, dlg, CN_NO_SELECT);
                refresh_session_buttons(ssd, dlg, conf);
            } else {
                /* 复位与控件同名的 Conf 值：主机名空、端口 22、SSH。 */
                cn_history_refilling = true;
                if (ssd->hostbox)
                    dlg_editbox_set(ssd->hostbox, dlg, "");
                conf_set_str(conf, CONF_host, "");
                if (ssd->portbox)
                    dlg_editbox_set(ssd->portbox, dlg, "22");
                conf_set_int(conf, CONF_port, 22);
                if (ssd->protradio) {
                    conf_set_int(conf, CONF_protocol, PROT_SSH);
                    dlg_refresh(ssd->protradio, dlg);
                }
                if (ssd->userbox)
                    dlg_editbox_set(ssd->userbox, dlg, "");
                conf_set_str(conf, CONF_username, "");

                /*
                 * 密码不进 Conf，存在 cmdline 槽位里；回填闸门要立起来，
                 * 否则 dlg_editbox_set 发出的 EN_CHANGE 会被当成用户清空，
                 * 虽然这次结果也是空，但 cn_password_cleared_by_user 的
                 * 语义不能被程序重置悄悄改写。
                 */
                cn_passbox_refilling = true;
                if (ssd->passbox)
                    dlg_editbox_set(ssd->passbox, dlg, "");
                cn_passbox_refilling = false;
                cmdline_set_password(NULL);
                cn_history_refilling = false;

                /* 表单变了：刷新按钮可用态，并按新主机名过滤历史显示。 */
                cn_session_buttons_changed(dlg, conf);
                cn_filter_history_from_host(dlg, conf);

                /* 滤波重建后可能恢复了旧选中，这里最后清一次，确保终态。 */
                {
                    int listid = ssd->listbox
                        ? dlg_get_ctrl_base_id(dlg, ssd->listbox) : -1;
                    if (listid >= 0 && dlg_get_platform_window(dlg))
                        SendDlgItemMessage((HWND)dlg_get_platform_window(dlg),
                                           listid + 1, LB_SETCURSEL,
                                           (WPARAM)-1, 0);
                }
            }
        } else if (!ssd->midsession &&
                   ssd->loadkeybutton && ctrl == ssd->loadkeybutton) {
            /*
             * cn: 「载入密钥」。主机名与端口没填齐时不做跳转，先让
             * 用户补齐目标 —— 密钥是给某个具体连接用的，没有目标
             * 就跳过去也填不出所以然。
             */
            if (!session_page_inputs_filled(conf)) {
                dlg_info_msg(dlg, CN_INPUT_INCOMPLETE_MSG);
                return;
            }
            /* 切过去之后把焦点送进私钥框，省用户一次点击。 */
            cn_focus_keyfile_on_refresh = true;
            {
                if (!dlg_navigate_to(dlg, "连接/SSH/认证/证书")) {
                    cn_focus_keyfile_on_refresh = false;
                    dlg_info_msg(dlg, "无法打开密钥设置页，请从左侧分类手动进入"
                                 "「连接 / SSH / 认证 / 证书」。");
                }
            }
        } else if (!ssd->midsession &&
                   ssd->xferbutton && ctrl == ssd->xferbutton) {
            /*
             * cn: 「文件传输」。前置条件与「连接」完全一致：先允许用
             * 历史列表里选中的条目补齐主机名与端口，再校验填齐，再拦
             * 协议前缀。区别只是不走 SSH 终端，而是直接进传输界面。
             */
            if (!conf_launchable(conf) &&
                conf_get_int(conf, CONF_protocol) != PROT_SERIAL) {
                int i = dlg_listbox_index(ssd->listbox, dlg);
                if (i >= 0) {
                    int id = dlg_listbox_getid(ssd->listbox, dlg, i);
                    if (id >= 0 && id < ssd->nhistory) {
                        struct recent_conn *rc = &ssd->history[id];
                        conf_set_str(conf, CONF_host, rc->host);
                        if (rc->port > 0)
                            conf_set_int(conf, CONF_port, rc->port);
                    }
                }
            }
            if (!session_page_inputs_filled(conf)) {
                dlg_info_msg(dlg, CN_INPUT_INCOMPLETE_MSG);
                refresh_session_buttons(ssd, dlg, conf);
                return;
            }
            if (conf_get_int(conf, CONF_protocol) != PROT_SSH) {
                dlg_info_msg(dlg, "文件传输仅支持 SSH 连接。");
                return;
            }
            /*
             * cn: 传输窗口是独立窗口，没有地方补认证信息，所以这里
             * 必须四项齐全才放行 —— 缺哪项就点名要哪项，别让人反复
             * 猜是哪里没填。
             */
            {
                char *missing = cn_ssh_creds_missing(conf);
                if (missing) {
                    dlg_info_msg(dlg, missing);
                    refresh_session_buttons(ssd, dlg, conf);
                    return;
                }
            }
            {
                char *msg = cn_hostbox_scheme_complaint(conf);
                if (msg) {
                    dlg_info_msg(dlg, msg);
                    sfree(msg);
                    return;
                }
            }
            if (conf_launchable(conf)) {
                /*
                 * cn: 「保存会话」未勾选时本次不写入历史，也不做目录归档。
                 * 勾选（默认）时行为与加复选框之前完全一致。
                 */
                if (cn_save_session_request) {
                    add_recent_conn(conf_get_str(conf, CONF_host),
                                    conf_get_int(conf, CONF_port),
                                    conf_get_str_ambi(conf, CONF_username, NULL),
                                    cn_password_for_history(),
                                    conf_get_int(conf, CONF_protocol),
                                    cn_session_logtype_request != 0);
                    cn_adopt_current_folder(ssd, conf);
                }
            }
            /*
             * 就地打开传输窗口：配置框保持显示，加载动画转完（传输窗口
             * 就绪）才结束对话框。
             *
             * ⚠️ 错误提示必须由本处理器自己弹（owner = 配置框，可见）。
             * sftp_window_open 是同步的，早先它内部拿未显示的传输主窗
             * 弹 MessageBox，弹框不被置前、还把嵌套模态循环独占 GUI
             * 线程，外层 ShinyDialogBox 循环被堵死，配置框所有退出方式
             * 全部失效（2026-11-06 实测事故）。现在底层只返回错误文案，
             * 弹框结束后本处理器正常返回，外层循环得以继续。
             *
             * 等待期间 sftp_pump 泵消息，配置框与加载动画照常活动；
             * 打开函数内部有 opening 挡板，连接期间重复点击不会叠出
             * 第二条连接。失败时不置 cn_session_wants_xfer、不 dlg_end，
             * 保留配置框供改参数重试。
             */
            /*
             * cn: 与「连接」同一道确认：清单为空直接放行，有改动才
             * 问「仅本次 / 长期」。选长期就把改动落盘，然后继续开
             * 传输窗口；点 ❌ 则什么都不做（连窗口都不开）。
             */
            {
                CnLaunchChoice lc = dlg_confirm_launch(dlg);
                if (lc == CN_LAUNCH_CANCEL)
                    return;
                if (lc == CN_LAUNCH_PERSIST) {
                    char *errmsg = cn_persist_default_settings(conf);
                    if (errmsg) {
                        dlg_error_msg(dlg, errmsg);
                        sfree(errmsg);
                        return;
                    }
                    dlg_mark_clean(dlg);
                }
            }
            /*
             * cn: 互斥闸门。进入真正耗时的开窗之前先占位 —— 开窗期间
             * sftp_pump 会泵消息，配置框上「连接」按钮此时仍可被点到，
             * 不拦就是两条连接并行（2026-12-04 主人实测）。
             * 占位失败说明另一个操作已经在跑，弹提示后原地放弃。
             */
            if (!cn_busy_try_begin()) {
                dlg_error_msg(dlg, "传输窗口正在打开中。");
                return;
            }
            {
                char *err;
                bool was_stopped;

                /*
                 * cn: 进入「操作中」—— 本按钮变红字「停止」，另一个
                 * 置灰。与「连接」完全同一套观感（2026-12-04 主人要求）。
                 *
                 * 顺序要点：cn_op_begin 会改按钮文案，而 sftpwin.c 找
                 * 转圈锚点时按属性标记认人（见 cn_find_xfer_button_child），
                 * 与文案无关 —— 这正是那颗雷被拆掉的地方。若哪天退回
                 * 按文字匹配，这里改文案会让锚点当场失联。
                 */
                cn_op_begin(dlg, ssd, CN_OP_XFER);
                /* 打开停止标志窗口期：只在这一次开窗过程里有效。 */
                cn_xfer_stop_arm();

                err = sftp_window_open(conf, NULL);

                was_stopped = cn_xfer_stop_requested();
                cn_xfer_stop_disarm();
                cn_op_end(dlg, ssd);
                cn_busy_end();

                if (was_stopped) {
                    /*
                     * 用户主动停止：静默收尾。不弹提示、不开窗、
                     * 配置框原样留着（连接已在底层收干净）。
                     */
                    cn_op_stop_requested = false;
                    sfree(err);
                    refresh_session_buttons(ssd, dlg, conf);
                    return;
                }
                if (err) {
                    /* dlg_error_msg 以 dp->hwnd（配置框）为 owner，天然可见 */
                    dlg_error_msg(dlg, err);
                    sfree(err);
                    refresh_session_buttons(ssd, dlg, conf);
                } else if (sftp_window_is_open()) {
                    cn_session_wants_xfer = true;
                    dlg_end(dlg, 1);
                } else {
                    /*
                     * 既没错误文案、窗口也没开 —— 只会是「打开途中被停」
                     * 这一条路（对应 sftpwin.c 的静默取消出口）。当停止
                     * 处理，什么都不做。
                     */
                    refresh_session_buttons(ssd, dlg, conf);
                }
            }
        } else if (!ssd->midsession &&
                   ssd->initbutton && ctrl == ssd->initbutton) {
            cn_restore_factory_defaults(ssd, dlg, conf);
        } else if (!ssd->midsession &&
                   conf_get_int(conf, CONF_protocol) != PROT_SERIAL &&
                   ssd->newfolderbutton && ctrl == ssd->newfolderbutton) {
            cn_new_folder(ssd, dlg);
        } else if (!ssd->midsession &&
                   conf_get_int(conf, CONF_protocol) != PROT_SERIAL &&
                   ssd->delbutton && ctrl == ssd->delbutton) {
            int i = dlg_listbox_index(ssd->listbox, dlg);
            if (i < 0) {
                dlg_beep(dlg);
            } else {
                int id = dlg_listbox_getid(ssd->listbox, dlg, i);
                if (id >= 0 && id < ssd->nhistory) {
                    del_recent_conn(ssd->history[id].host,
                                    ssd->history[id].port,
                                    ssd->history[id].username);
                    cn_history_invalidate(ssd);
                    refresh_history(ssd, dlg, CN_NO_SELECT);
                } else if (CN_IS_FOLDER_ID(id)) {
                    /*
                     * 选中目录行时「删除」删的是目录本身，会话只退回
                     * 未归类、不跟着消失。
                     */
                    int f = CN_FOLDER_OF_ID(id);
                    if (f >= 0 && f < ssd->nfolders) {
                        del_recent_folder(ssd->folders[f]);
                        cn_history_invalidate(ssd);
                        refresh_history(ssd, dlg, CN_NO_SELECT);
                    }
                } else {
                    /* 「..」返回行不是可删的对象。 */
                    dlg_beep(dlg);
                }
            }
        } else if (!ssd->midsession && ctrl == ssd->cancelbutton) {
            /*
             * cn: 「退出」按钮。这个按钮的控件 ID 被映射成系统
             * IDCANCEL（见 controls.c 里 button.iscancel 的处理），
             * 而按钮点击默认让 winctrl_handle_command 返回 false，
             * 消息就落到 Windows 对话框管理器的默认处理上直接关窗
             * —— 未保存的改动被无声丢弃。这里认领这次点击
             * （action_handled），关不关窗完全由下面的判断说了算：
             * 有改动就走与标题栏 X 相同的确认流程，用户点「取消」
             * 时留在配置框里。
             */
            dlg->action_handled = true;
            switch (dlg_confirm_quit(dlg)) {
              case CN_QUIT_DISCARD:
                /* 放弃改动，直接关窗。 */
                dlg_end(dlg, 0);
                break;
              case CN_QUIT_SAVE:
                /*
                 * 保存并退出：先落盘，成功才关窗。落盘失败就留在
                 * 配置框里，让用户看见错误、还有机会重试或改。
                 */
                {
                    char *errmsg = cn_persist_default_settings(conf);
                    if (errmsg) {
                        dlg_error_msg(dlg, errmsg);
                        sfree(errmsg);
                    } else {
                        dlg_mark_clean(dlg);
                        dlg_end(dlg, 0);
                    }
                }
                break;
              case CN_QUIT_STAY:
              default:
                /* 取消：什么都不做，留在配置框里。 */
                break;
            }
        } else if (ctrl == ssd->okbutton) {
            /* 退出时关闭窗口固定为「从不」。 */
            conf_set_int(conf, CONF_close_on_exit, FORCE_OFF);
            if (ssd->midsession) {
                /* In a mid-session Change Settings, Apply takes effect
                 * at once, but the box stays open so that further
                 * settings can be changed and applied as well. */
                if (!dlg_apply_config(dlg))
                    dlg_end(dlg, 1);
                else {
                    /* 已保存，应用/撤销按钮回到置灰状态。 */
                    dlg_mark_clean(dlg);
                    dlg_info_msg(dlg, "修改成功！");
                }
                return;
            }
            /*
             * If no host name has been entered, fall back to the
             * history entry selected in the list box. Under the serial
             * backend the list is irrelevant: the host box is the
             * serial port picker, and the history holds network hosts.
             */
            if (!conf_launchable(conf) &&
                conf_get_int(conf, CONF_protocol) != PROT_SERIAL) {
                int i = dlg_listbox_index(ssd->listbox, dlg);
                if (i >= 0) {
                    int id = dlg_listbox_getid(ssd->listbox, dlg, i);
                    if (id >= 0 && id < ssd->nhistory) {
                        struct recent_conn *rc = &ssd->history[id];
                        conf_set_str(conf, CONF_host, rc->host);
                        if (rc->port > 0)
                            conf_set_int(conf, CONF_port, rc->port);
                    }
                }
            }
            /*
             * cn: SSH / Telnet 下要求主机名与端口都填了才放行。历史
             * 列表回填发生在上面，所以从列表里选一条再点「连接」不会
             * 被这道门拦住。
             */
            if (!session_page_inputs_filled(conf)) {
                dlg_info_msg(dlg, CN_INPUT_INCOMPLETE_MSG);
                refresh_session_buttons(ssd, dlg, conf);
                return;
            }
            if (conf_launchable(conf)) {
                /*
                 * 主机名里带了 https:// 之类的协议前缀。SSH 层会把它
                 * 按 host:port 拆开，主机名退化成 "https"，最终报
                 * 「主机不存在」，用户根本看不出是格式问题。在这里
                 * 拦下来，明确告之主机名不能带协议。
                 *
                 * 串口模式下这个框是串口选择器，CONF_host 里可能残留
                 * 上一次网络配置填的网址，故只在网络协议下检查。
                 */
                {
                    char *msg = cn_hostbox_scheme_complaint(conf);
                    if (msg) {
                        dlg_info_msg(dlg, msg);
                        sfree(msg);
                        return;
                    }
                }
                /*
                 * cn: 启动前先问改动怎么生效。清单为空直接放行；
                 * 有改动才弹「仅本次生效 / 长期生效」。点 ❌ 则取消
                 * 本次连接；其余情况都继续连，不中断、不重复触发。
                 */
                {
                    CnLaunchChoice lc = dlg_confirm_launch(dlg);
                    if (lc == CN_LAUNCH_CANCEL)
                        return;
                    if (lc == CN_LAUNCH_PERSIST) {
                        char *errmsg = cn_persist_default_settings(conf);
                        if (errmsg) {
                            dlg_error_msg(dlg, errmsg);
                            sfree(errmsg);
                            return;
                        }
                        dlg_mark_clean(dlg);
                    }
                }
                /*
                 * Only network connections go into the history: the
                 * serial port box holds a device name, not a host, and
                 * the neighbouring box is a baud rate rather than a
                 * port number.
                 */
                if (conf_get_int(conf, CONF_protocol) != PROT_SERIAL &&
                    cn_save_session_request) {
                    add_recent_conn(conf_get_str(conf, CONF_host),
                                    conf_get_int(conf, CONF_port),
                                    conf_get_str_ambi(conf, CONF_username, NULL),
                                    cn_password_for_history(),
                                    conf_get_int(conf, CONF_protocol),
                                    cn_session_logtype_request != 0);
                    cn_adopt_current_folder(ssd, conf);
                }
                /*
                 * cn: 与「文件传输」一致的反馈 —— 先转圈，对端有回包就
                 * 打勾，然后才关配置框、开终端窗口；连不上就停在配置框
                 * 里报错，改完还能重试。
                 *
                 * 只对网络协议走探测：串口是本机设备，直接开就行，硬套
                 * 探测只会平白多一次失败机会。
                 *
                 * ⚠️ 探测只做 TCP 三次握手（见 cn_probe_tcp_connect）。
                 * 端口开着就算通过，认证/密码错这类问题仍由正式窗口处理。
                 */
                if (conf_get_int(conf, CONF_protocol) != PROT_SERIAL) {
                    RECT ar;
                    CnLoading ld;
                    char *perr = NULL;
                    bool ok;
                    DWORD t_probe;

                    /*
                     * cn: 互斥闸门。「连接」探测期间要泵消息，配置框上
                     * 「文件传输」按钮仍可被点到 —— 不拦就是两条连接
                     * 并行（2026-12-04 主人实测）。占位失败就提示并放弃。
                     */
                    if (!cn_busy_try_begin()) {
                        dlg_error_msg(dlg, "传输窗口正在打开中。");
                        return;
                    }

                    /*
                     * 锚点：借用「文件传输」按钮的位置。
                     *
                     * 「连接」按钮左右两侧各只有 4 像素缝隙（左「文件
                     * 传输」右「退出」），18px 的转圈贴哪边都会压到邻
                     * 按钮上；贴上方又离按钮太远、落到端口框边上。
                     * 主人 2026-12-04 明确要求：就用「文件传输」按钮
                     * 左侧框外那个位置 —— 那里是已经设计好的锚点，不
                     * 遮挡任何控件，且与文件传输的观感完全统一。
                     */
                    if (cn_find_button_rect(dlg, L"文件传输", &ar))
                        cn_loading_create(&ld, dlg->hwnd, &ar, NULL);
                    else
                        memset(&ld, 0, sizeof(ld));

                    SetCursor(LoadCursor(NULL, IDC_APPSTARTING));
                    /*
                     * 进入「操作中」：本按钮变红字「停止」，另一个置灰。
                     * 再点本按钮即请求中断（handler 开头已拦）。
                     */
                    cn_op_begin(dlg, ssd, CN_OP_CONNECT);

                    t_probe = GetTickCount();
                    ok = cn_probe_tcp_connect(conf_get_str(conf, CONF_host),
                                              conf_get_int(conf, CONF_port),
                                              cn_probe_pump_cb, &ld,
                                              &perr);
                    /*
                     * 本机/局域网连接常常几十毫秒就通了，转圈根本来不及
                     * 画出来就被结果盖掉，观感上等于「没转圈」。所以设一个
                     * 最小显示时长：不足 400ms 就补足，让主人确实看到转。
                     *
                     * 补时期间也可能点停止 —— 分段泵、每段查一次标志，
                     * 一旦点了就提前跳出，不再补足。
                     */
                    if (!cn_op_stop_requested) {
                        DWORD spent = GetTickCount() - t_probe;
                        DWORD left = spent < 400 ? 400 - spent : 0;

                        while (left > 0 && !cn_op_stop_requested) {
                            DWORD step = left > 30 ? 30 : left;
                            cn_loading_pump_ms(&ld, (int)step);
                            left -= step;
                        }
                    }
                    /*
                     * 结果符号：
                     *   · 成功            -> 绿勾，停 300ms
                     *   · 失败            -> 红叉，停 500ms
                     *   · 用户点了停止    -> 不画勾叉，直接收起转圈
                     *
                     * 定格停留也分段泵：这期间点「停止」意味着「别开窗
                     * 了」，立刻收起转圈退出。
                     */
                    if (cn_op_stop_requested) {
                        cn_loading_destroy(&ld);
                    } else {
                        DWORD left = ok ? 300 : 500;

                        cn_loading_set_done(&ld, ok);
                        while (left > 0 && !cn_op_stop_requested) {
                            DWORD step = left > 30 ? 30 : left;
                            cn_loading_pump_ms(&ld, (int)step);
                            left -= step;
                        }
                        cn_loading_destroy(&ld);
                    }
                    SetCursor(LoadCursor(NULL, IDC_ARROW));
                    /* 退出操作状态：恢复文案与配色、放开互斥闸门。 */
                    cn_op_end(dlg, ssd);
                    cn_busy_end();

                    if (cn_op_stop_requested) {
                        /* 用户主动停止：静默收尾，按「什么都没发生」。 */
                        cn_op_stop_requested = false;
                        sfree(perr);
                        refresh_session_buttons(ssd, dlg, conf);
                        return;
                    }

                    if (!ok) {
                        dlg_error_msg(dlg, perr ? perr : "连接失败。");
                        sfree(perr);
                        refresh_session_buttons(ssd, dlg, conf);
                        return;
                    }
                    sfree(perr);
                }
                dlg_end(dlg, 1);
            } else
                dlg_info_msg(dlg, "请先输入主机名称（或 IP 地址），"
                             "或从历史连接记录中选择一项。");
        } else if (ctrl == ssd->cancelbutton) {
            if (ssd->midsession) {
                /* 撤销最近一步修改；平台不支持历史时退回取消语义。 */
                if (!dlg_undo_change(dlg))
                    dlg_end(dlg, 0);
            } else {
                dlg_end(dlg, 0);
            }
        }
    }
}

struct charclass_data {
    dlgcontrol *listbox, *editbox, *button;
};

static void charclass_handler(dlgcontrol *ctrl, dlgparam *dlg,
                              void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct charclass_data *ccd =
        (struct charclass_data *)ctrl->context.p;

    if (event == EVENT_REFRESH) {
        if (ctrl == ccd->listbox) {
            int i;
            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            for (i = 0; i < 128; i++) {
                char str[100];
                sprintf(str, "%d\t(0x%02X)\t%c\t%d", i, i,
                        (i >= 0x21 && i != 0x7F) ? i : ' ',
                        conf_get_int_int(conf, CONF_wordness, i));
                dlg_listbox_add(ctrl, dlg, str);
            }
            dlg_update_done(ctrl, dlg);
        }
    } else if (event == EVENT_ACTION) {
        if (ctrl == ccd->button) {
            char *str;
            int i, n;
            str = dlg_editbox_get(ccd->editbox, dlg);
            n = atoi(str);
            sfree(str);
            for (i = 0; i < 128; i++) {
                if (dlg_listbox_issel(ccd->listbox, dlg, i))
                    conf_set_int_int(conf, CONF_wordness, i, n);
            }
            dlg_refresh(ccd->listbox, dlg);
        }
    }
}

struct colour_data {
    dlgcontrol *listbox, *redit, *gedit, *bedit, *button;
};

/* Array of the user-visible colour names defined in the list macro in
 * putty.h */
static const char *const colours[] = {
    #define CONF_COLOUR_NAME_DECL(id,name) name,
    CONF_COLOUR_LIST(CONF_COLOUR_NAME_DECL)
    #undef CONF_COLOUR_NAME_DECL
};

static void colour_handler(dlgcontrol *ctrl, dlgparam *dlg,
                            void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct colour_data *cd =
        (struct colour_data *)ctrl->context.p;
    bool update = false, clear = false;
    int r, g, b;

    if (event == EVENT_REFRESH) {
        if (ctrl == cd->listbox) {
            int i;
            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            for (i = 0; i < lenof(colours); i++)
                dlg_listbox_add(ctrl, dlg, colours[i]);
            dlg_update_done(ctrl, dlg);
            clear = true;
            update = true;
        }
    } else if (event == EVENT_SELCHANGE) {
        if (ctrl == cd->listbox) {
            /* The user has selected a colour. Update the RGB text. */
            int i = dlg_listbox_index(ctrl, dlg);
            if (i < 0) {
                clear = true;
            } else {
                clear = false;
                r = conf_get_int_int(conf, CONF_colours, i*3+0);
                g = conf_get_int_int(conf, CONF_colours, i*3+1);
                b = conf_get_int_int(conf, CONF_colours, i*3+2);
            }
            update = true;
        }
    } else if (event == EVENT_VALCHANGE) {
        if (ctrl == cd->redit || ctrl == cd->gedit || ctrl == cd->bedit) {
            /* The user has changed the colour using the edit boxes. */
            char *str;
            int i, cval;

            str = dlg_editbox_get(ctrl, dlg);
            cval = atoi(str);
            sfree(str);
            if (cval > 255) cval = 255;
            if (cval < 0)   cval = 0;

            i = dlg_listbox_index(cd->listbox, dlg);
            if (i >= 0) {
                if (ctrl == cd->redit)
                    conf_set_int_int(conf, CONF_colours, i*3+0, cval);
                else if (ctrl == cd->gedit)
                    conf_set_int_int(conf, CONF_colours, i*3+1, cval);
                else if (ctrl == cd->bedit)
                    conf_set_int_int(conf, CONF_colours, i*3+2, cval);
            }
        }
    } else if (event == EVENT_ACTION) {
        if (ctrl == cd->button) {
            int i = dlg_listbox_index(cd->listbox, dlg);
            if (i < 0) {
                dlg_beep(dlg);
                return;
            }
            /*
             * Start a colour selector, which will send us an
             * EVENT_CALLBACK when it's finished and allow us to
             * pick up the results.
             */
            dlg_coloursel_start(ctrl, dlg,
                                conf_get_int_int(conf, CONF_colours, i*3+0),
                                conf_get_int_int(conf, CONF_colours, i*3+1),
                                conf_get_int_int(conf, CONF_colours, i*3+2));
        }
    } else if (event == EVENT_CALLBACK) {
        if (ctrl == cd->button) {
            int i = dlg_listbox_index(cd->listbox, dlg);
            /*
             * Collect the results of the colour selector. Will
             * return nonzero on success, or zero if the colour
             * selector did nothing (user hit Cancel, for example).
             */
            if (dlg_coloursel_results(ctrl, dlg, &r, &g, &b)) {
                conf_set_int_int(conf, CONF_colours, i*3+0, r);
                conf_set_int_int(conf, CONF_colours, i*3+1, g);
                conf_set_int_int(conf, CONF_colours, i*3+2, b);
                clear = false;
                update = true;
            }
        }
    }

    if (update) {
        if (clear) {
            dlg_editbox_set(cd->redit, dlg, "");
            dlg_editbox_set(cd->gedit, dlg, "");
            dlg_editbox_set(cd->bedit, dlg, "");
        } else {
            char buf[40];
            sprintf(buf, "%d", r); dlg_editbox_set(cd->redit, dlg, buf);
            sprintf(buf, "%d", g); dlg_editbox_set(cd->gedit, dlg, buf);
            sprintf(buf, "%d", b); dlg_editbox_set(cd->bedit, dlg, buf);
        }
    }
}

/*
 * cn: 终端语法高亮的配置面板「窗口/高亮」（2026-12-05）。
 *
 * 规则存在 CONF_hl_rules 这一个字符串里，每行一条（格式见 conf.h 开头）。
 * 这里不另存副本：刷新列表时从配置里重新逐行解析，增删改排序都调用
 * cn-highlight 的按行编辑函数（cn_hl_rules_*）改这段文本再写回配置。
 * 列表项的 id 是该行在规则文本里的物理行号；解析不了的行照样列出
 * （颜色一栏写「无法解析」），用户能看到并删掉它。保存门禁与改动清单
 * 靠实时比对配置对象，自动生效。
 *
 * 编辑区（匹配内容、颜色、五个开关）只是对话框里的临时状态，每次都
 * 从控件读，直到用户点「添加」或「修改」才写回配置。
 */
struct hl_data {
    dlgcontrol *listbox;
    dlgcontrol *pattern, *colour;
    dlgcontrol *flags[5];           /* 正则、区分大小写、整词、加粗、下划线 */
    dlgcontrol *addbutton, *modbutton, *rembutton;
    dlgcontrol *upbutton, *downbutton, *defbutton;
};

/* 五个开关对应的标志位，顺序与面板上的复选框一致 */
static const int hl_flag_bits[5] = {
    CN_HL_F_REGEX, CN_HL_F_CASE, CN_HL_F_WORD, CN_HL_F_BOLD, CN_HL_F_UNDER,
};

/*
 * 颜色下拉框的 18 项。名字取自上面的 colours[] 表（与「窗口/颜色」面板
 * 的叫法一致），name 是那张表里的序号。调色板索引 0-7 是 ANSI 的八个
 * 普通色，8-15 是对应的粗（亮）色。
 */
static const struct { int colour; int name; } hl_colour_menu[] = {
    { 256, 0 },                    /* 默认前景 */
    { 258, 2 },                    /* 默认背景 */
    { 0, 6 },  { 1, 8 },  { 2, 10 }, { 3, 12 },
    { 4, 14 }, { 5, 16 }, { 6, 18 }, { 7, 20 },
    { 8, 7 },  { 9, 9 },  { 10, 11 }, { 11, 13 },
    { 12, 15 }, { 13, 17 }, { 14, 19 }, { 15, 21 },
};

static bool hl_blank_line(const char *s)
{
    for (; *s; s++)
        if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n')
            return false;
    return true;
}

/* 调色板索引的显示名；下拉框的 18 项之外显示「第 N 号」，调用方 sfree */
static char *hl_colour_name(int colour)
{
    size_t i;

    for (i = 0; i < lenof(hl_colour_menu); i++)
        if (hl_colour_menu[i].colour == colour)
            return dupstr(colours[hl_colour_menu[i].name]);
    return dupprintf("第 %d 号", colour);
}

/* 列表里「类型」一栏的文字，调用方 sfree */
static char *hl_type_text(int flags)
{
    return dupprintf("%s%s%s%s%s",
                     (flags & CN_HL_F_REGEX) ? "正则" : "关键词",
                     (flags & CN_HL_F_CASE) ? "，区分大小写" : "",
                     (flags & CN_HL_F_WORD) ? "，整词" : "",
                     (flags & CN_HL_F_BOLD) ? "，加粗" : "",
                     (flags & CN_HL_F_UNDER) ? "，下划线" : "");
}

/*
 * 列表里显示用的匹配内容：超过 48 字节的截短并加省略号，不切在多字节
 * 字符的中间。只影响显示，「修改」时取的是配置里的完整内容。
 */
static char *hl_shorten(const char *s)
{
    size_t n = strlen(s), cut = 48;

    if (n <= cut)
        return dupstr(s);
    while (cut > 0 && (((unsigned char)s[cut]) & 0xC0) == 0x80)
        cut--;
    return dupprintf("%.*s…", (int)cut, s);
}

/* 把一条规则（匹配内容、颜色、标志位）填进编辑区 */
static void hl_fill_editor(struct hl_data *hd, dlgparam *dlg,
                           const char *pattern, int colour, int flags)
{
    int i, index = -1;

    dlg_update_start(hd->colour, dlg);
    dlg_listbox_clear(hd->colour, dlg);
    for (i = 0; i < (int)lenof(hl_colour_menu); i++) {
        dlg_listbox_addwithid(hd->colour, dlg,
                              colours[hl_colour_menu[i].name],
                              hl_colour_menu[i].colour);
        if (hl_colour_menu[i].colour == colour)
            index = i;
    }
    if (index < 0) {
        /*
         * 下拉框的 18 项之外的颜色（扩展色等）：临时追加一项并选上
         * 它，保证这条规则的颜色不会被悄悄换成别的。
         */
        char *name = hl_colour_name(colour);

        dlg_listbox_addwithid(hd->colour, dlg, name, colour);
        sfree(name);
        index = i;
    }
    dlg_listbox_select(hd->colour, dlg, index);
    dlg_update_done(hd->colour, dlg);
    dlg_editbox_set(hd->pattern, dlg, pattern);
    for (i = 0; i < 5; i++)
        dlg_checkbox_set(hd->flags[i], dlg, (flags & hl_flag_bits[i]) != 0);
}

/* 把规则文本里第 line 行填进编辑区；解析不了的行把原文放进匹配内容 */
static void hl_load_line(struct hl_data *hd, dlgparam *dlg,
                         const char *rules, int line)
{
    char *text = cn_hl_rules_get(rules, line);
    char *pattern;
    int colour, flags;

    if (!text)
        return;
    if (cn_hl_parse_line(text, &pattern, &colour, &flags, NULL, 0)) {
        hl_fill_editor(hd, dlg, pattern, colour, flags);
        sfree(pattern);
    } else {
        hl_fill_editor(hd, dlg, text, 9, CN_HL_F_WORD);
    }
    sfree(text);
}

/*
 * 重建规则列表。select_line 大于 0 时选中该物理行号对应的项，并把
 * 这一条填进编辑区；否则不选中任何项，编辑区回到「新增一条」的状态
 * （颜色取 ANSI 红(粗)、整词匹配）。程序设置选中项不会触发选择变化
 * 事件，所以填编辑区要在这里自己做。
 */
static void hl_fill_list(struct hl_data *hd, dlgparam *dlg, Conf *conf,
                         int select_line)
{
    const char *rules = conf_get_str(conf, CONF_hl_rules);
    int n = cn_hl_rules_lines(rules);
    int line, added = 0, index = -1;

    dlg_update_start(hd->listbox, dlg);
    dlg_listbox_clear(hd->listbox, dlg);
    for (line = 1; line <= n; line++) {
        char *text = cn_hl_rules_get(rules, line);
        char *pattern, *name, *type, *shown, *disp;
        int colour, flags;

        if (!text)
            continue;
        if (hl_blank_line(text)) {
            sfree(text);
            continue;
        }
        if (cn_hl_parse_line(text, &pattern, &colour, &flags,
                             NULL, 0)) {
            name = hl_colour_name(colour);
            type = hl_type_text(flags);
            shown = hl_shorten(pattern);
            sfree(pattern);
        } else {
            name = dupstr("无法解析");
            type = dupstr("");
            shown = hl_shorten(text);
        }
        disp = dupprintf("%s\t%s\t%s", shown, name, type);
        sfree(shown);
        sfree(name);
        sfree(type);
        sfree(text);
        dlg_listbox_addwithid(hd->listbox, dlg, disp, line);
        sfree(disp);
        if (line == select_line)
            index = added;
        added++;
    }
    dlg_update_done(hd->listbox, dlg);
    if (index >= 0) {
        dlg_listbox_select(hd->listbox, dlg, index);
        hl_load_line(hd, dlg, conf_get_str(conf, CONF_hl_rules),
                     select_line);
    } else {
        hl_fill_editor(hd, dlg, "", 9, CN_HL_F_WORD);
    }
}

/* 当前选中的物理行号（从 1 数）；没有选中项时返回 0 */
static int hl_selected_line(struct hl_data *hd, dlgparam *dlg)
{
    int i = dlg_listbox_index(hd->listbox, dlg);

    return i >= 0 ? dlg_listbox_getid(hd->listbox, dlg, i) : 0;
}

/* 读编辑区，返回格式化好的一条规则（调用方 sfree） */
static char *hl_read_editor(struct hl_data *hd, dlgparam *dlg)
{
    char *pattern = dlg_editbox_get(hd->pattern, dlg), *line;
    int i = dlg_listbox_index(hd->colour, dlg);
    int colour = i >= 0 ? dlg_listbox_getid(hd->colour, dlg, i) : 9;
    int flags = 0;

    for (i = 0; i < 5; i++)
        if (dlg_checkbox_get(hd->flags[i], dlg))
            flags |= hl_flag_bits[i];
    line = cn_hl_format_line(pattern, colour, flags);
    sfree(pattern);
    return line;
}

/* 写回规则文本。写完之后原来从配置里取的指针就不能再用了 */
static void hl_set_rules(Conf *conf, const char *rules)
{
    conf_set_str(conf, CONF_hl_rules, rules);
}

/*
 * cn_highlight_validate 对单行文本给出的说明以「第 1 行：」开头。面板里
 * 校验的就是用户正在编辑的这一条，行号没有意义，去掉再显示。
 */
static const char *hl_strip_lineno(const char *msg)
{
    static const char prefix[] = "第 1 行：";
    size_t n = sizeof(prefix) - 1;

    return !strncmp(msg, prefix, n) ? msg + n : msg;
}

static void hl_handler(dlgcontrol *ctrl, dlgparam *dlg,
                       void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct hl_data *hd = (struct hl_data *)ctrl->context.p;
    const char *rules = conf_get_str(conf, CONF_hl_rules);
    char buf[160];

    if (event == EVENT_REFRESH) {
        if (ctrl == hd->listbox)
            hl_fill_list(hd, dlg, conf, 0);
        return;
    }

    if (event == EVENT_SELCHANGE && ctrl == hd->listbox) {
        int line = hl_selected_line(hd, dlg);

        if (line > 0)
            hl_load_line(hd, dlg, rules, line);
        return;
    }

    if (event != EVENT_ACTION)
        return;

    if (ctrl == hd->defbutton) {
        if (strcmp(rules, CN_HL_DEFAULT_RULES) != 0 &&
            dlg_confirm_changes(dlg, "恢复默认高亮规则",
                                "确定要放弃当前的全部规则，"
                                "恢复为内置的默认规则吗？")) {
            hl_set_rules(conf, CN_HL_DEFAULT_RULES);
            hl_fill_list(hd, dlg, conf, 0);
        }
        return;
    }

    if (ctrl == hd->addbutton) {
        char *text = hl_read_editor(hd, dlg);
        char *err = cn_highlight_validate(text);
        char *out;

        if (err) {
            dlg_error_msg(dlg, hl_strip_lineno(err));
            sfree(err);
        } else if (cn_hl_rules_count(rules) >= CN_HL_MAX_RULES) {
            snprintf(buf, sizeof(buf),
                     "规则不能超过 %d 条，请先删除一些规则。",
                     CN_HL_MAX_RULES);
            dlg_error_msg(dlg, buf);
        } else {
            out = cn_hl_rules_add(rules, text);
            hl_set_rules(conf, out);
            /* 新加的那条在最后，选上它 */
            hl_fill_list(hd, dlg, conf,
                         cn_hl_rules_neighbour(out, 0, false));
            sfree(out);
        }
        sfree(text);
        return;
    }

    if (ctrl == hd->modbutton) {
        int line = hl_selected_line(hd, dlg);
        char *text, *err, *out;

        if (line <= 0) {
            dlg_beep(dlg);
            return;
        }
        text = hl_read_editor(hd, dlg);
        err = cn_highlight_validate(text);
        if (err) {
            dlg_error_msg(dlg, hl_strip_lineno(err));
            sfree(err);
            sfree(text);
            return;
        }
        out = cn_hl_rules_replace(rules, line, text);
        hl_set_rules(conf, out);
        sfree(out);
        sfree(text);
        hl_fill_list(hd, dlg, conf, line);
        return;
    }

    if (ctrl == hd->rembutton) {
        int line = hl_selected_line(hd, dlg), select;
        char *out;

        if (line <= 0) {
            dlg_beep(dlg);
            return;
        }
        out = cn_hl_rules_remove(rules, line);
        hl_set_rules(conf, out);
        /*
         * 删除后接着选中原位置的下一项；它后面没有别的规则时往前
         * 找，都没有就不选。
         */
        select = cn_hl_rules_neighbour(out, line - 1, true);
        if (!select)
            select = cn_hl_rules_neighbour(out, line, false);
        sfree(out);
        hl_fill_list(hd, dlg, conf, select);
        return;
    }

    if (ctrl == hd->upbutton || ctrl == hd->downbutton) {
        int line = hl_selected_line(hd, dlg);
        bool up = (ctrl == hd->upbutton);
        int other;
        char *out;

        if (line <= 0) {
            dlg_beep(dlg);
            return;
        }
        other = cn_hl_rules_neighbour(rules, line, !up);
        if (!other)
            return;                       /* 已经到头 */
        out = cn_hl_rules_move(rules, line, up);
        hl_set_rules(conf, out);
        sfree(out);
        /* 换位之后这条规则就在对方原来的位置上 */
        hl_fill_list(hd, dlg, conf, other);
    }
}

/*
 * cn: 「窗口/颜色」面板的「从 MobaXterm 导入」按钮。找到 MobaXterm 的
 * 配置文件后把它的配色读进来，经用户确认再写入 22 项调色板；对方文件
 * 里没有定义的项保持当前值。读取只认 [Colors] 段的颜色行，会话、
 * 密码等其他内容不会被读出来。
 */
static void moba_import_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct colour_data *cd = (struct colour_data *)ctrl->context.p;
    cn_moba_palette pal;
    char *path, *msg;
    int i, c, sel;

    if (event != EVENT_ACTION)
        return;

    path = cn_moba_palette_locate();
    if (!path) {
        dlg_error_msg(dlg,
                      "没有找到 MobaXterm 的配置文件。\n\n"
                      "会在以下两个位置查找：\n"
                      "%APPDATA%\\MobaXterm\\MobaXterm.ini\n"
                      "%USERPROFILE%\\Documents\\MobaXterm\\MobaXterm.ini");
        return;
    }
    for (i = 0; i < CONF_NCOLOURS; i++)
        for (c = 0; c < 3; c++)
            pal.rgb[i][c] =
                (unsigned char)conf_get_int_int(conf, CONF_colours, i*3+c);
    pal.found = 0;
    if (!cn_moba_palette_load(path, &pal)) {
        sfree(path);
        dlg_error_msg(dlg, "在 MobaXterm 的配置文件里没有找到配色。");
        return;
    }
    sfree(path);

    msg = dupprintf(
        "从 MobaXterm 的配置里读到了 %d 项颜色，导入后会替换本页"
        "的全部配色。\n\n"
        "有 3 项在 MobaXterm 里没有单独定义，会取近似值：粗体前景取"
        "它的亮白，粗体背景取它的亮黑，光标上的文字取它的背景色。"
        "\n\n确定导入吗？",
        pal.found);
    if (dlg_confirm_changes(dlg, "从 MobaXterm 导入配色", msg)) {
        cn_moba_palette_apply(&pal, conf);
        /*
         * 列表里还是那 22 个名字，不用重建；把选中项的 RGB 换成新值。
         * 原先没有选中项时选中第一项，让导入的结果立刻看得见。
         */
        sel = dlg_listbox_index(cd->listbox, dlg);
        if (sel < 0) {
            sel = 0;
            dlg_listbox_select(cd->listbox, dlg, 0);
        }
        for (c = 0; c < 3; c++) {
            char buf[16];

            sprintf(buf, "%d", conf_get_int_int(conf, CONF_colours,
                                                sel*3+c));
            dlg_editbox_set(c == 0 ? cd->redit :
                            c == 1 ? cd->gedit : cd->bedit, dlg, buf);
        }
    }
    sfree(msg);
}

struct ttymodes_data {
    dlgcontrol *valradio, *valbox, *setbutton, *listbox;
};

static void ttymodes_handler(dlgcontrol *ctrl, dlgparam *dlg,
                             void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct ttymodes_data *td =
        (struct ttymodes_data *)ctrl->context.p;

    if (event == EVENT_REFRESH) {
        if (ctrl == td->listbox) {
            char *key, *val;
            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            for (val = conf_get_str_strs(conf, CONF_ttymodes, NULL, &key);
                 val != NULL;
                 val = conf_get_str_strs(conf, CONF_ttymodes, key, &key)) {
                char *disp = dupprintf("%s\t%s", key,
                                       (val[0] == 'A') ? "(自动)" :
                                       ((val[0] == 'N') ? "(不发送)"
                                                        : val+1));
                dlg_listbox_add(ctrl, dlg, disp);
                sfree(disp);
            }
            dlg_update_done(ctrl, dlg);
        } else if (ctrl == td->valradio) {
            dlg_radiobutton_set(ctrl, dlg, 0);
        }
    } else if (event == EVENT_SELCHANGE) {
        if (ctrl == td->listbox) {
            int ind = dlg_listbox_index(td->listbox, dlg);
            char *val;
            if (ind < 0) {
                return; /* no item selected */
            }
            val = conf_get_str_str(conf, CONF_ttymodes,
                                   conf_get_str_nthstrkey(conf, CONF_ttymodes,
                                                          ind));
            assert(val != NULL);
            /* Do this first to defuse side-effects on radio buttons: */
            dlg_editbox_set(td->valbox, dlg, val+1);
            dlg_radiobutton_set(td->valradio, dlg,
                                val[0] == 'A' ? 0 : (val[0] == 'N' ? 1 : 2));
        }
    } else if (event == EVENT_VALCHANGE) {
        if (ctrl == td->valbox) {
            /* If they're editing the text box, we assume they want its
             * value to be used. */
            dlg_radiobutton_set(td->valradio, dlg, 2);
        }
    } else if (event == EVENT_ACTION) {
        if (ctrl == td->setbutton) {
            int ind = dlg_listbox_index(td->listbox, dlg);
            const char *key;
            char *str, *val;
            char type;

            {
                const char types[] = {'A', 'N', 'V'};
                int button = dlg_radiobutton_get(td->valradio, dlg);
                assert(button >= 0 && button < lenof(types));
                type = types[button];
            }

            /* Construct new entry */
            if (ind >= 0) {
                key = conf_get_str_nthstrkey(conf, CONF_ttymodes, ind);
                str = (type == 'V' ? dlg_editbox_get(td->valbox, dlg)
                                   : dupstr(""));
                val = dupprintf("%c%s", type, str);
                sfree(str);
                conf_set_str_str(conf, CONF_ttymodes, key, val);
                sfree(val);
                dlg_refresh(td->listbox, dlg);
                dlg_listbox_select(td->listbox, dlg, ind);
            } else {
                /* Not a multisel listbox, so this means nothing selected */
                dlg_beep(dlg);
            }
        }
    }
}

struct environ_data {
    dlgcontrol *varbox, *valbox, *addbutton, *rembutton, *listbox;
};

static void environ_handler(dlgcontrol *ctrl, dlgparam *dlg,
                            void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct environ_data *ed =
        (struct environ_data *)ctrl->context.p;

    if (event == EVENT_REFRESH) {
        if (ctrl == ed->listbox) {
            char *key, *val;
            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            for (val = conf_get_str_strs(conf, CONF_environmt, NULL, &key);
                 val != NULL;
                 val = conf_get_str_strs(conf, CONF_environmt, key, &key)) {
                char *p = dupprintf("%s\t%s", key, val);
                dlg_listbox_add(ctrl, dlg, p);
                sfree(p);
            }
            dlg_update_done(ctrl, dlg);
        }
    } else if (event == EVENT_ACTION) {
        if (ctrl == ed->addbutton) {
            char *key, *val, *str;
            key = dlg_editbox_get(ed->varbox, dlg);
            if (!*key) {
                sfree(key);
                dlg_beep(dlg);
                return;
            }
            val = dlg_editbox_get(ed->valbox, dlg);
            if (!*val) {
                sfree(key);
                sfree(val);
                dlg_beep(dlg);
                return;
            }
            conf_set_str_str(conf, CONF_environmt, key, val);
            str = dupcat(key, "\t", val);
            dlg_editbox_set(ed->varbox, dlg, "");
            dlg_editbox_set(ed->valbox, dlg, "");
            sfree(str);
            sfree(key);
            sfree(val);
            dlg_refresh(ed->listbox, dlg);
        } else if (ctrl == ed->rembutton) {
            int i = dlg_listbox_index(ed->listbox, dlg);
            if (i < 0) {
                dlg_beep(dlg);
            } else {
                char *key, *val;

                key = conf_get_str_nthstrkey(conf, CONF_environmt, i);
                if (key) {
                    /* Populate controls with the entry we're about to delete
                     * for ease of editing */
                    val = conf_get_str_str(conf, CONF_environmt, key);
                    dlg_editbox_set(ed->varbox, dlg, key);
                    dlg_editbox_set(ed->valbox, dlg, val);
                    /* And delete it */
                    conf_del_str_str(conf, CONF_environmt, key);
                }
            }
            dlg_refresh(ed->listbox, dlg);
        }
    }
}

struct portfwd_data {
    dlgcontrol *addbutton, *rembutton, *listbox;
    dlgcontrol *sourcebox, *destbox, *direction;
#ifndef NO_IPV6
    dlgcontrol *addressfamily;
#endif
};

static void portfwd_handler(dlgcontrol *ctrl, dlgparam *dlg,
                            void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct portfwd_data *pfd =
        (struct portfwd_data *)ctrl->context.p;

    if (event == EVENT_REFRESH) {
        if (ctrl == pfd->listbox) {
            char *key, *val;
            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            for (val = conf_get_str_strs(conf, CONF_portfwd, NULL, &key);
                 val != NULL;
                 val = conf_get_str_strs(conf, CONF_portfwd, key, &key)) {
                char *p;
                if (!strcmp(val, "D")) {
                    char *L;
                    /*
                     * A dynamic forwarding is stored as L12345=D or
                     * 6L12345=D (since it's mutually exclusive with
                     * L12345=anything else), but displayed as D12345
                     * to match the fiction that 'Local', 'Remote' and
                     * 'Dynamic' are three distinct modes and also to
                     * align with OpenSSH's command line option syntax
                     * that people will already be used to. So, for
                     * display purposes, find the L in the key string
                     * and turn it into a D.
                     */
                    p = dupprintf("%s\t", key);
                    L = strchr(p, 'L');
                    if (L) *L = 'D';
                } else
                    p = dupprintf("%s\t%s", key, val);
                dlg_listbox_add(ctrl, dlg, p);
                sfree(p);
            }
            dlg_update_done(ctrl, dlg);
        } else if (ctrl == pfd->direction) {
            /*
             * Default is Local.
             */
            dlg_radiobutton_set(ctrl, dlg, 0);
#ifndef NO_IPV6
        } else if (ctrl == pfd->addressfamily) {
            dlg_radiobutton_set(ctrl, dlg, 0);
#endif
        }
    } else if (event == EVENT_ACTION) {
        if (ctrl == pfd->addbutton) {
            const char *family, *type;
            char *src, *key, *val;
            int whichbutton;

#ifndef NO_IPV6
            whichbutton = dlg_radiobutton_get(pfd->addressfamily, dlg);
            if (whichbutton == 1)
                family = "4";
            else if (whichbutton == 2)
                family = "6";
            else
#endif
                family = "";

            whichbutton = dlg_radiobutton_get(pfd->direction, dlg);
            if (whichbutton == 0)
                type = "L";
            else if (whichbutton == 1)
                type = "R";
            else
                type = "D";

            src = dlg_editbox_get(pfd->sourcebox, dlg);
            if (!*src) {
                dlg_error_msg(dlg, "必须指定源端口号");
                sfree(src);
                return;
            }
            if (*type != 'D') {
                val = dlg_editbox_get(pfd->destbox, dlg);
                if (!*val || !host_strchr(val, ':')) {
                    dlg_error_msg(dlg,
                                  "目标地址需按 host.name:port 格式填写");
                    sfree(src);
                    sfree(val);
                    return;
                }
            } else {
                type = "L";
                val = dupstr("D");     /* special case */
            }

            key = dupcat(family, type, src);
            sfree(src);

            if (conf_get_str_str_opt(conf, CONF_portfwd, key)) {
                dlg_error_msg(dlg, "指定的转发已经存在");
            } else {
                conf_set_str_str(conf, CONF_portfwd, key, val);
            }

            sfree(key);
            sfree(val);
            dlg_refresh(pfd->listbox, dlg);
        } else if (ctrl == pfd->rembutton) {
            int i = dlg_listbox_index(pfd->listbox, dlg);
            if (i < 0) {
                dlg_beep(dlg);
            } else {
                char *key, *p;
                const char *val;

                key = conf_get_str_nthstrkey(conf, CONF_portfwd, i);
                if (key) {
                    static const char *const afs = "A46";
                    static const char *const dirs = "LRD";
                    const char *afp;
                    int dir;
#ifndef NO_IPV6
                    int idx;
#endif

                    /* Populate controls with the entry we're about to delete
                     * for ease of editing */
                    p = key;

                    afp = strchr(afs, *p);
#ifndef NO_IPV6
                    idx = afp ? afp-afs : 0;
#endif
                    if (afp)
                        p++;
#ifndef NO_IPV6
                    dlg_radiobutton_set(pfd->addressfamily, dlg, idx);
#endif

                    dir = *p;

                    val = conf_get_str_str(conf, CONF_portfwd, key);
                    if (!strcmp(val, "D")) {
                        dir = 'D';
                        val = "";
                    }

                    dlg_radiobutton_set(pfd->direction, dlg,
                                        strchr(dirs, dir) - dirs);
                    p++;

                    dlg_editbox_set(pfd->sourcebox, dlg, p);
                    dlg_editbox_set(pfd->destbox, dlg, val);
                    /* And delete it */
                    conf_del_str_str(conf, CONF_portfwd, key);
                }
            }
            dlg_refresh(pfd->listbox, dlg);
        }
    }
}

struct manual_hostkey_data {
    dlgcontrol *addbutton, *rembutton, *listbox, *keybox;
};

static void manual_hostkey_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                   void *data, int event)
{
    Conf *conf = (Conf *)data;
    struct manual_hostkey_data *mh =
        (struct manual_hostkey_data *)ctrl->context.p;

    if (event == EVENT_REFRESH) {
        if (ctrl == mh->listbox) {
            char *key, *val;
            dlg_update_start(ctrl, dlg);
            dlg_listbox_clear(ctrl, dlg);
            for (val = conf_get_str_strs(conf, CONF_ssh_manual_hostkeys,
                                         NULL, &key);
                 val != NULL;
                 val = conf_get_str_strs(conf, CONF_ssh_manual_hostkeys,
                                         key, &key)) {
                dlg_listbox_add(ctrl, dlg, key);
            }
            dlg_update_done(ctrl, dlg);
        }
    } else if (event == EVENT_ACTION) {
        if (ctrl == mh->addbutton) {
            char *key;

            key = dlg_editbox_get(mh->keybox, dlg);
            if (!*key) {
                dlg_error_msg(dlg, "必须指定主机密钥或指纹");
                sfree(key);
                return;
            }

            if (!validate_manual_hostkey(key)) {
                dlg_error_msg(dlg, "主机密钥格式无效");
            } else if (conf_get_str_str_opt(conf, CONF_ssh_manual_hostkeys,
                                            key)) {
                dlg_error_msg(dlg, "指定的主机密钥已存在");
            } else {
                conf_set_str_str(conf, CONF_ssh_manual_hostkeys, key, "");
            }

            sfree(key);
            dlg_refresh(mh->listbox, dlg);
        } else if (ctrl == mh->rembutton) {
            int i = dlg_listbox_index(mh->listbox, dlg);
            if (i < 0) {
                dlg_beep(dlg);
            } else {
                char *key;

                key = conf_get_str_nthstrkey(conf, CONF_ssh_manual_hostkeys, i);
                if (key) {
                    dlg_editbox_set(mh->keybox, dlg, key);
                    /* And delete it */
                    conf_del_str_str(conf, CONF_ssh_manual_hostkeys, key);
                }
            }
            dlg_refresh(mh->listbox, dlg);
        }
    }
}

static void clipboard_selector_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                       void *data, int event)
{
    Conf *conf = (Conf *)data;
    int setting = ctrl->context.i;
#ifdef NAMED_CLIPBOARDS
    int strsetting = ctrl->context2.i;
#endif

    static const struct {
        const char *name;
        int id;
    } options[] = {
        {"无动作", CLIPUI_NONE},
        {CLIPNAME_IMPLICIT, CLIPUI_IMPLICIT},
        {CLIPNAME_EXPLICIT, CLIPUI_EXPLICIT},
    };

    if (event == EVENT_REFRESH) {
        int i, val = conf_get_int(conf, setting);

        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);

#ifdef NAMED_CLIPBOARDS
        for (i = 0; i < lenof(options); i++)
            dlg_listbox_add(ctrl, dlg, options[i].name);
        if (val == CLIPUI_CUSTOM) {
            const char *sval = conf_get_str(conf, strsetting);
            for (i = 0; i < lenof(options); i++)
                if (!strcmp(sval, options[i].name))
                    break;             /* needs escaping */
            if (i < lenof(options) || sval[0] == '=') {
                char *escaped = dupcat("=", sval);
                dlg_editbox_set(ctrl, dlg, escaped);
                sfree(escaped);
            } else {
                dlg_editbox_set(ctrl, dlg, sval);
            }
        } else {
            dlg_editbox_set(ctrl, dlg, options[0].name); /* fallback */
            for (i = 0; i < lenof(options); i++)
                if (val == options[i].id)
                    dlg_editbox_set(ctrl, dlg, options[i].name);
        }
#else
        for (i = 0; i < lenof(options); i++)
            dlg_listbox_addwithid(ctrl, dlg, options[i].name, options[i].id);
        dlg_listbox_select(ctrl, dlg, 0); /* fallback */
        for (i = 0; i < lenof(options); i++)
            if (val == options[i].id)
                dlg_listbox_select(ctrl, dlg, i);
#endif
        dlg_update_done(ctrl, dlg);
    } else if (event == EVENT_SELCHANGE
#ifdef NAMED_CLIPBOARDS
               || event == EVENT_VALCHANGE
#endif
        ) {
#ifdef NAMED_CLIPBOARDS
        char *sval = dlg_editbox_get(ctrl, dlg);
        int i;

        for (i = 0; i < lenof(options); i++)
            if (!strcmp(sval, options[i].name)) {
                conf_set_int(conf, setting, options[i].id);
                conf_set_str(conf, strsetting, "");
                break;
            }
        if (i == lenof(options)) {
            conf_set_int(conf, setting, CLIPUI_CUSTOM);
            if (sval[0] == '=')
                sval++;
            conf_set_str(conf, strsetting, sval);
        }

        sfree(sval);
#else
        int index = dlg_listbox_index(ctrl, dlg);
        if (index >= 0) {
            int val = dlg_listbox_getid(ctrl, dlg, index);
            conf_set_int(conf, setting, val);
        }
#endif
    }
}

static void clipboard_control(struct controlset *s, const char *label,
                              char shortcut, int percentage, HelpCtx helpctx,
                              int setting, int strsetting)
{
#ifdef NAMED_CLIPBOARDS
    ctrl_combobox(s, label, shortcut, percentage, helpctx,
                  clipboard_selector_handler, I(setting), I(strsetting));
#else
    /* strsetting isn't needed in this case */
    ctrl_droplist(s, label, shortcut, percentage, helpctx,
                  clipboard_selector_handler, I(setting));
#endif
}

/*
 * cn: 本地 F 键绑定下拉框（2026-11-26）。context.i 是 CONF_fkey_fN 主键，
 * 列表项 id 是 putty.h 的 CN_FKEY_* 编码 —— 和 conf_data.c 的中文显示名
 * 表同一套值，改动清单才能直接说「F3 本地快捷键：… → …」。
 */
static void cn_fkey_handler(dlgcontrol *ctrl, dlgparam *dlg,
                            void *data, int event)
{
    Conf *conf = (Conf *)data;
    static const struct { int id; const char *name; } actions[] = {
        { CN_FKEY_NONE, "未绑定" },
        { CN_FKEY_NEWSESS, "新建会话" },
        { CN_FKEY_RESTART, "重启会话" },
        { CN_FKEY_LOGSTART, "开始记录日志" },
        { CN_FKEY_LOGSTOP, "停止记录日志" },
        { CN_FKEY_RESET, "复位终端" },
        { CN_FKEY_FULLSCREEN, "切换全屏" },
        { CN_FKEY_COPYALL, "复制全部到剪贴板" },
        { CN_FKEY_XFER, "打开文件传输" },
        { CN_FKEY_COPYSESSION, "复制会话文本" },
        { CN_FKEY_SCROLLTOP, "滚动到顶部" },
        { CN_FKEY_SCROLLBOTTOM, "滚动到底部" },
        { CN_FKEY_SHOWLOG, "查看日志" },
        { CN_FKEY_DUPSESS, "复制新会话" },
        { CN_FKEY_CLRSB, "清除回滚缓存" },
        { CN_FKEY_RECONF, "重新配置会话" },
    };

    if (event == EVENT_REFRESH) {
        int val = conf_get_int(conf, ctrl->context.i);
        int select = 0;

        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);
        for (int i = 0; i < lenof(actions); i++) {
            dlg_listbox_addwithid(ctrl, dlg, actions[i].name, actions[i].id);
            if (actions[i].id == val)
                select = i;
        }
        dlg_listbox_select(ctrl, dlg, select);
        dlg_update_done(ctrl, dlg);
    } else if (event == EVENT_SELCHANGE) {
        int index = dlg_listbox_index(ctrl, dlg);
        if (index >= 0)
            conf_set_int(conf, ctrl->context.i,
                         dlg_listbox_getid(ctrl, dlg, index));
    }
}

void proxy_type_handler(dlgcontrol *ctrl, dlgparam *dlg,
                        void *data, int event)
{
    Conf *conf = (Conf *)data;
    if (event == EVENT_REFRESH) {
        /*
         * We must fetch the previously configured value from the Conf
         * before we start modifying the drop-down list, otherwise the
         * spurious SELCHANGE we trigger in the process will overwrite
         * the value we wanted to keep.
         */
        int proxy_type = conf_get_int(conf, CONF_proxy_type);

        dlg_update_start(ctrl, dlg);
        dlg_listbox_clear(ctrl, dlg);

        int index_to_select = 0, current_index = 0;

#define ADD(id, title) do {                                     \
            dlg_listbox_addwithid(ctrl, dlg, title, id);        \
            if (id == proxy_type)                               \
                index_to_select = current_index;                \
            current_index++;                                    \
        } while (0)

        ADD(PROXY_NONE, "无");
        ADD(PROXY_SOCKS5, "SOCKS 5");
        ADD(PROXY_SOCKS4, "SOCKS 4");
        ADD(PROXY_HTTP, "HTTP 连接");
        if (ssh_proxy_supported) {
            ADD(PROXY_SSH_TCPIP, "通过 SSH 代理使用端口转发");
            ADD(PROXY_SSH_EXEC, "通过 SSH 代理执行命令");
            ADD(PROXY_SSH_SUBSYSTEM, "通过 SSH 代理调用子系统");
        }
        if (ctrl->context.i & PROXY_UI_FLAG_LOCAL) {
            ADD(PROXY_CMD, "本地（运行外部程序连接）");
        }
        ADD(PROXY_TELNET, "Telnet（发送临时命令）");

#undef ADD

        dlg_listbox_select(ctrl, dlg, index_to_select);

        dlg_update_done(ctrl, dlg);
    } else if (event == EVENT_SELCHANGE) {
        int i = dlg_listbox_index(ctrl, dlg);
        if (i < 0)
            i = AUTO;
        else
            i = dlg_listbox_getid(ctrl, dlg, i);
        conf_set_int(conf, CONF_proxy_type, i);
    }
}

static void host_ca_button_handler(dlgcontrol *ctrl, dlgparam *dp,
                                   void *data, int event)
{
    if (event == EVENT_ACTION)
        show_ca_config_box(dp);
}

void setup_config_box(struct controlbox *b, bool midsession,
                      int protocol, int protcfginfo)
{
    const struct BackendVtable *backvt;
    struct controlset *s;
    struct sessionsaver_data *ssd;
    struct charclass_data *ccd;
    struct colour_data *cd;
    struct ttymodes_data *td;
    struct environ_data *ed;
    struct portfwd_data *pfd;
    struct manual_hostkey_data *mh;
    dlgcontrol *c;
    bool resize_forbidden = false;
    char *str;

    ssd = (struct sessionsaver_data *)
        ctrl_alloc_with_free(b, sizeof(struct sessionsaver_data),
                             sessionsaver_data_free);
    memset(ssd, 0, sizeof(*ssd));
    ssd->midsession = midsession;
    /* cn: 让主机名 / 端口输入框能触发按钮状态重算。 */
    cn_session_ssd = ssd;

    /*
     * The standard panel that appears at the bottom of all panels:
     * Open, Cancel, Apply etc.
     */
    s = ctrl_getset(b, "", "", "");
    ctrl_columns(s, 5, 20, 20, 20, 20, 20);
    ssd->savebutton = ctrl_pushbutton(s, "保存(V)", 'v',
                                      HELPCTX(no_help),
                                      sessionsaver_handler, P(ssd));
    ssd->savebutton->column = 0;
    ssd->okbutton = ctrl_pushbutton(s,
                                    (midsession ? "应用(A)" : "连接(O)"),
                                    (char)(midsession ? 'a' : 'o'),
                                    HELPCTX(no_help),
                                    sessionsaver_handler, P(ssd));
    ssd->okbutton->button.isdefault = true;
    ssd->okbutton->column = 3;
    /*
     * cn: 「文件传输」紧挨在「连接」左侧。前置条件与「连接」相同，
     * 点下去不进终端而是直接开传输窗口。
     *
     * 快捷键用 'f'：这一页的 a/c/d/n/o/p/r/s/t/u/v/w/x 都已被占用。
     */
    if (!midsession) {
        ssd->xferbutton = ctrl_pushbutton(s, "文件传输(F)", 'f',
                                          HELPCTX(no_help),
                                          sessionsaver_handler, P(ssd));
        ssd->xferbutton->column = 2;
    }
    ssd->cancelbutton = ctrl_pushbutton(s,
                                        (midsession ? "撤销(U)" : "退出(C)"),
                                        (char)(midsession ? 'u' : 'c'),
                                        HELPCTX(no_help),
                                        sessionsaver_handler, P(ssd));
    ssd->cancelbutton->button.iscancel = true;
    ssd->cancelbutton->column = 4;
    if (midsession) {
        /* 会话设置窗口：应用/撤销按钮的置灰状态由修改历史驱动。 */
        b->apply_button = ssd->okbutton;
        b->undo_button = ssd->cancelbutton;
    } else if (ssd->savebutton) {
        /* cn: the startup box's save button is dirty-gated the same
         * way (disabled until the settings change, rebased after each
         * successful save). */
        b->apply_button = ssd->savebutton;
    }
    /* We carefully don't close the 5-column part, so that platform-
     * specific add-ons can put extra buttons alongside Open and Cancel. */

    /*
     * The Session panel.
     */
    str = dupprintf("%s 会话基本设置", appname);
    ctrl_settitle(b, "会话", str);
    sfree(str);

    if (!midsession) {
        struct hostport *hp = (struct hostport *)
            ctrl_alloc(b, sizeof(struct hostport));
        memset(hp, 0, sizeof(*hp));
        hp->ssd = ssd;          /* cn: 协议切换时更新会话页按钮 */

        s = ctrl_getset(b, "会话", "hostport",
                        "填写要连接的目标地址");
        /*
         * cn: 「连接类型」置顶 —— 单选组排在整个面板第一行，往下才是
         * 主机名/端口、用户名/凭据。set 初始就是单列，radio 直接铺满
         * 整行即可（再调一次 columns(1) 会踩布局器 1→1 的断言），
         * radio 后收回两列开主机名/端口。
         */
        c = ctrl_text(s, "连接类型：", HELPCTX(session_hostname));
        /* cn change: full-width row; the three buttons are spread
         * evenly across it by radioline_common's nacross logic. */
        c = ctrl_radiobuttons(s, NULL, NO_SHORTCUT, 3,
                              HELPCTX(session_hostname),
                              config_protocols_handler, P(hp));
        /*
         * cn: 三个选项在整行内均分居中。
         *
         * 这一行跨满面板，而 SSH / 串口 / Telnet 三个标签都很短；
         * 按列左对齐会让最后一列右侧空出一大截。置 cn_center 后每列
         * 的「圆圈 + 标签」整体居中，三个选项分别落在 1/6、1/2、5/6，
         * 视觉上均匀铺开。
         */
        c->radio.cn_center = true;
        hp->protradio = c;
        ssd->protradio = c;   /* cn: 历史条目回填协议后刷新用 */
        c->radio.buttons = sresize(c->radio.buttons, PROTOCOL_LIMIT, char *);
        c->radio.shortcuts = sresize(c->radio.shortcuts, PROTOCOL_LIMIT, char);
        c->radio.buttondata = sresize(c->radio.buttondata, PROTOCOL_LIMIT,
                                      intorptr);
        assert(c->radio.nbuttons == 0);
        /* UI design assumes there exists at least one 'real' radio button */
        assert(n_ui_backends > 0 && n_ui_backends < PROTOCOL_LIMIT);
        for (size_t i = 0; i < n_ui_backends; i++) {
            assert(backends[i]);
            c->radio.buttons[c->radio.nbuttons] =
                dupstr(backends[i]->displayname_tc);
            c->radio.shortcuts[c->radio.nbuttons] =
                (backends[i]->protocol == PROT_SSH ? 's' :
                 backends[i]->protocol == PROT_SERIAL ? 'r' :
                 backends[i]->protocol == PROT_RAW ? 'w' :  /* FIXME unused */
                 NO_SHORTCUT);
            c->radio.buttondata[c->radio.nbuttons] =
                I(backends[i]->protocol);
            c->radio.nbuttons++;
        }
        /* UI design assumes there exists at least one droplist entry */
        assert(backends[c->radio.nbuttons]);

        c->radio.buttons[c->radio.nbuttons] = dupstr("Telnet");
        c->radio.shortcuts[c->radio.nbuttons] = 't';
        c->radio.buttondata[c->radio.nbuttons] = I(PROT_TELNET);
        c->radio.nbuttons++;

        /*
         * cn: 端口/波特率框要完整显示 5~6 位并容纳插入点，25% 列宽
         * 只有约 40 像素，第三位后光标就顶到可视边界。这里把左列
         * 收窄、右列加宽，主机框仍足够长，端口框可稳定显示六位。
         */
        ctrl_columns(s, 2, 62, 38);
        /*
         * cn: 必须保持 ctrl_combobox（has_list=true）——串口模式下这
         * 个控件兼任端口选择器，下拉列表是功能必需（dlg_listbox_*
         * 对无列表控件会触发断言）。网络模式下列表留空不再灌历史，
         * 配合 dialog.c 的箭头盖绘按「列表为空」动态生效：网络模式
         * 看不到箭头也点不出下拉，串口模式端口选择器完好。历史连接
         * 的选择走下方会话列表（双击回填主机与端口）。
         */
        c = ctrl_combobox(s, HOST_BOX_TITLE, 'n', 100,
                          HELPCTX(session_hostname),
                          config_host_handler, I(0), I(0));
        c->column = 0;
        /*
         * cn: 主机名只收 ASCII。中文/全角标点在这套消息循环下会显示
         * 成 GBK 字节乱码（见 ascii_edit_subclass 的说明），而主机名
         * 本来也不会用中文。
         */
        c->editbox.cn_ascii_only = true;
        hp->host = c;
        ssd->hostbox = c;
        c = ctrl_combobox(s, PORT_BOX_TITLE, 'p', 100,
                          HELPCTX(session_hostname),
                          config_port_handler, I(0), I(0));
        /* cn: 端口/波特率框只收数字；位数上限由 config_port_handler
         * 按协议刷新时设定（网络 5 位、串口 6 位）。 */
        c->editbox.cn_digit_only = true;
        c->editbox.cn_max_digits = 5;
        c->column = 1;
        hp->port = c;
        ssd->portbox = c;

        /*
         * cn: 第二组 —— 「用户名」与「凭据（密码）」。
         *
         * 布局意图：第一行只放两个标签，第二行放两个输入框，最右侧
         * 一列（15%）留给「载入密钥」按钮。
         *
         * 两行的实现方式不同：
         *   标签行用 ctrl_text —— 宽度由它所在的列决定，正好压在下面
         *   输入框的正上方，形成「标题在上、输入框在下」的竖排关系。
         *   输入框行用 percentwidth=100 —— 走 editboxfw 分支，label 传
         *   NULL 时它只画 Edit 框并铺满整列，不会再挤出一个空标签占位。
         *
         * 早先试过 percentwidth=1 想让标签和框同行的做法：staticedit
         * 按百分比算框的起点，1% 只能算出不到一像素，框直接消失。
         *
         * 开新列组之前必须先收回单列 —— ctrl_columns 有断言
         * s->ncolumns == 1 || ncolumns == 1，连开两组会直接断言失败。
         */
        ctrl_columns(s, 1, 100);
        /*
         * cn: 列宽 42/44/14。
         *
         * 第二列（44%）给「凭据（密码）」，第三列（14%）给「载入密钥」。
         *
         * 密码框内部现在嵌了清除和眼睛两个图标，它们占掉右侧约 31px，
         * 所以这一列得比原来的 35% 宽一些 —— 44% 换算下来约 111px，
         * 扣掉图标区还剩约 80px 给口令本身，长口令不会一进去就滚。
         * 标签「凭据（密码）：」七个字符实测约 84px，44% 也放得下。
         *
         * 「密钥」两字约 24px，14% 约 35px 够用。
         */
        ctrl_columns(s, 3, 42, 44, 14);
        c = ctrl_text(s, "用户名：", HELPCTX(session_hostname));
        c->column = 0;
        c = ctrl_text(s, "凭据（密码）：", HELPCTX(session_hostname));
        c->column = 1;
        /*
         * cn: 第三列这一行留空，给下一行的「密钥」按钮让位。少一个占位，
         * 「密钥」就会顶到标签行（实测 y=124，而密码框在 y=141），跟
         * 「凭据（密码）：」挤成一条，看着像没对齐。
         */
        c = ctrl_text(s, "", HELPCTX(no_help));
        c->column = 2;

        c = ctrl_editbox(s, NULL, 'u', 100,
                         HELPCTX(session_hostname),
                         config_user_handler, I(0), I(0));
        c->column = 0;
        /* cn: 用户名同样只收 ASCII，理由与主机名框一致。 */
        c->editbox.cn_ascii_only = true;
        ssd->userbox = c;
        c = ctrl_editbox(s, NULL, 'w', 100,
                         HELPCTX(session_hostname),
                         config_pass_handler, I(0), I(0));
        c->column = 1;
        /* cn: 密码掩码 —— 别把口令明晃晃地摊在屏幕上。 */
        c->editbox.password = true;
        ssd->passbox = c;
        /*
         * cn: 「载入密钥」。原来是「删除」下面的竖排按钮，现在挪到
         * 凭据框右侧 —— 它跟密码是同一个用途的两条路（密钥或口令），
         * 摆在一起用户一眼就知道二选一。仅在 SSH 下显示。
         *
         * 文案用「密钥」而不是「载入密钥」：这一列只有 14%，约 35px，
         * 而四个中文字在默认 GUI 字体下实测要 48px 以上，会被截成
         * 「载入密…」。两个字正好放得下。
         *
         * 明文切换不再是这颗按钮：它改成了密码框内部的一颗眼睛图标，
         * 见 windows/cn-passbox-icons.c。这里原来占 9% 的那一列也就
         * 收掉了，宽度还给密码框。
         */
        ssd->loadkeybutton = ctrl_pushbutton(s, "密钥", NO_SHORTCUT,
                                             HELPCTX(ssh_auth_privkey),
                                             sessionsaver_handler, P(ssd));
        ssd->loadkeybutton->column = 2;
        /*
         * cn: 按钮默认按 PUSHBTNHEIGHT（14 个对话框单位）画，比同排的
         * 输入框 EDITHEIGHT（12）高出 2 个单位 —— 当前 DPI 下就是 6px，
         * 顶边对齐、底边却探出输入框一截，看着像没对齐。这里让它改用
         * 输入框的高度，两个控件顶底都齐。
         */
        ssd->loadkeybutton->button.cn_editheight = true;

    }

    /*
     * The Load/Save panel is available even in mid-session.
     */
    s = ctrl_getset(b, "会话", "savedsessions",
                    midsession ? "保存当前会话设置" :
                    "已保存的会话");
    ctrl_columns(s, 2, 75, 25);
    ssd->listbox = ctrl_listbox(s, NULL, NO_SHORTCUT,
                                HELPCTX(session_saved),
                                sessionsaver_handler, P(ssd));
    ssd->listbox->column = 0;
    /*
     * cn: 行数 11 —— 会话页上方新增了「用户名 / 凭据」两行输入框，
     * 整个面板被往下推了约 42px；「退出时关闭窗口」下拉已移除，
     * 腾出的高度正好容纳 11 行列表（2026-11-07，主人指示）。
     *
     * WS_VSCROLL（由 Windows listbox 助手设置）会在历史条目超出可视
     * 范围时自动出现滚动条，因此行数不影响可访问的会话数量。
     */
    ssd->listbox->listbox.height = 11;
    /* 每行下方画一条细分隔线，让历史列表看起来像表格。 */
    ssd->listbox->listbox.ruledlines = true;
    /* 主机名与端口分两列显示，中间一条竖线，端口列宽固定。 */
    ssd->listbox->listbox.hostportcols = true;
    /* "Save" button lives in the standard panel at the bottom. */
    if (!midsession) {
        /*
         * cn: 「新目录」—— 在历史列表里插一个文件夹条目，用来给会话按
         * IP 归类。位置在「删除」正上方（由 cn_style_snapshot_buttons
         * 钉），点一下就新建并直接进入改名待改状态。
         */
        ssd->newfolderbutton = ctrl_pushbutton(s, "新目录", NO_SHORTCUT,
                                               HELPCTX(no_help),
                                               sessionsaver_handler, P(ssd));
        ssd->newfolderbutton->column = 1;
        ssd->delbutton = ctrl_pushbutton(s, "删除(D)", 'd',
                                         HELPCTX(session_saved),
                                         sessionsaver_handler, P(ssd));
        ssd->delbutton->column = 1;
        /* cn: 「清空↑」—— 只清空上方表单；会话历史条目一律不动。
         * 具体像素位置由 cn_style_snapshot_buttons 钉到列表顶部。 */
        ssd->resetbutton = ctrl_pushbutton(s, "清空↑", NO_SHORTCUT,
                                          HELPCTX(no_help),
                                          sessionsaver_handler, P(ssd));
        ssd->resetbutton->column = 1;
        ssd->resetbutton->button.cn_smallfont = true;
        /*
         * cn: 「初始化」—— 一键恢复软件内置的默认配置（2026-12-07
         * 主人要求）。位置紧贴在「清空↑」下方，由 cn_style_snapshot_buttons
         * 钉好；不改变已保存的历史会话，只重置当前正在编辑的配置。
         */
        ssd->initbutton = ctrl_pushbutton(s, "初始化", NO_SHORTCUT,
                                          HELPCTX(no_help),
                                          sessionsaver_handler, P(ssd));
        ssd->initbutton->column = 1;
        ssd->initbutton->button.cn_smallfont = true;
        /*
         * cn: 「记录日志」—— 一次性开关，只对本次连接生效。
         *
         * 2026-11-09 主人改版：由按钮改为复选框。原按钮靠文字变化
         * （记录日志 ↔ 关闭记录）表达状态，切页回来焦点被上游
         * SetFocus(treeview) 抢走，蓝框消失后光看文字容易忽略状态；
         * 复选框自带勾选态，不依赖焦点也能一眼看出开没开。
         *
         * 位置在右侧按钮列的顶部「清空↑ / 初始化」与底部「新目录 /
         * 删除」之间居中（具体像素位置由 cn_style_snapshot_buttons 钉）。
         * 勾选只改意图，不写 Conf、不点亮保存按钮 —— 这是「一次性」的
         * 全部含义，因此用自有 handler 而非 conf_checkbox_handler。
         */
        ssd->logbutton = ctrl_checkbox(s, "记录日志", NO_SHORTCUT,
                                       HELPCTX(logging_main),
                                       cn_session_logcheckbox_handler, P(ssd));
        ssd->logbutton->column = 1;
        /*
         * cn: 「保存会话」—— 默认勾选，与加框之前行为一致；取消勾选后
         * 本次连接/文件传输不写入「已保存的会话」。同日志框一样是一次性
         * 意图，不写 Conf、不触发保存按钮，只由 handler 改意图槽位。
         * 位置紧跟在「记录日志」下方（dialog.c 的布局函数钉）。
         */
        ssd->savebutton2 = ctrl_checkbox(s, "保存会话", NO_SHORTCUT,
                                         HELPCTX(no_help),
                                         cn_session_savecheckbox_handler,
                                         P(ssd));
        ssd->savebutton2->column = 1;
    } else {
        /* Disable the Delete button mid-session too, for UI consistency. */
        ssd->newfolderbutton = NULL;
        ssd->delbutton = NULL;
        ssd->resetbutton = NULL;
        ssd->initbutton = NULL;
        ssd->logbutton = NULL;
        ssd->savebutton2 = NULL;
    }
    ctrl_columns(s, 1, 100);
    /*
     * cn: 「退出时关闭窗口」下拉已按主人指示移除——会话页高度紧张，
     * 这行本来就只是固定「从不」的展示。行为保障在 sessionsaver_handler
     * 的 okbutton 分支里继续强制 CONF_close_on_exit = FORCE_OFF。
     */

    /*
     * The Session/Logging panel.
     */
    ctrl_settitle(b, "会话/日志记录", "会话日志记录选项");

    s = ctrl_getset(b, "会话/日志记录", "main", NULL);
    /*
     * The logging buttons change depending on whether SSH packet
     * logging can sensibly be available.
     */
    {
        const char *sshlogname, *sshrawlogname;
        if ((midsession && protocol == PROT_SSH) ||
            (!midsession && backend_vt_from_proto(PROT_SSH))) {
            sshlogname = "SSH 包";
            sshrawlogname = "SSH 包和 RAW 数据";
        } else {
            sshlogname = NULL;         /* this will disable both buttons */
            sshrawlogname = NULL;      /* this will just placate optimisers */
        }
        ctrl_radiobuttons(s, "会话日志记录：", NO_SHORTCUT, 2,
                          HELPCTX(logging_main),
                          loggingbuttons_handler,
                          I(CONF_logtype),
                          "无(T)", 't', I(LGTYP_NONE),
                          "可打印输出(P)", 'p', I(LGTYP_ASCII),
                          "所有会话输出(L)", 'l', I(LGTYP_DEBUG),
                          sshlogname, 's', I(LGTYP_PACKETS),
                          sshrawlogname, 'r', I(LGTYP_SSHRAW));
    }
    ctrl_filesel(s, "日志文件名(F)：", 'f',
                 FILTER_ALL_FILES, true, "选择会话的日志文件名",
                 HELPCTX(logging_filename),
                 conf_filesel_handler, I(CONF_logfilename));
    ctrl_text(s, "(日志文件名可以包含 &Y &M &D 表示年月日，"
              "&T 表示时间，&H 表示主机名称，"
              "&P 表示端口号，&& 表示 & 字符)",
              HELPCTX(logging_filename));
    ctrl_radiobuttons(s, "要记录的日志文件已存在时(E)：", 'e', 1,
                      HELPCTX(logging_exists),
                      conf_radiobutton_handler, I(CONF_logxfovr),
                      "总是覆盖", I(LGXF_OVR),
                      "总是添加到末尾", I(LGXF_APN),
                      "每次询问", I(LGXF_ASK));
    ctrl_checkbox(s, "快速刷新缓存到日志文件(U)", 'u',
                  HELPCTX(logging_flush),
                  conf_checkbox_handler, I(CONF_logflush));
    ctrl_checkbox(s, "包含行首标题(I)", 'i',
                  HELPCTX(logging_header),
                  conf_checkbox_handler, I(CONF_logheader));

    if ((midsession && protocol == PROT_SSH) ||
        (!midsession && backend_vt_from_proto(PROT_SSH))) {
        s = ctrl_getset(b, "会话/日志记录", "ssh",
                        "仅适用于 SSH 数据包日志记录的选项");
        ctrl_checkbox(s, "在日志中省略已知的密码字段(K)", 'k',
                      HELPCTX(logging_ssh_omit_password),
                      conf_checkbox_handler, I(CONF_logomitpass));
        ctrl_checkbox(s, "在日志中省略会话数据(D)", 'd',
                      HELPCTX(logging_ssh_omit_data),
                      conf_checkbox_handler, I(CONF_logomitdata));
    }

    /*
     * The Terminal panel.
     */
    ctrl_settitle(b, "终端", "终端模拟设置");

    s = ctrl_getset(b, "终端", "general", "设置各项终端选项");
    ctrl_checkbox(s, "初始启用自动换行(W)", 'w',
                  HELPCTX(terminal_autowrap),
                  conf_checkbox_handler, I(CONF_wrap_mode));
    ctrl_checkbox(s, "初始启用 DEC 原点模式（DEC Origin Mode）", 'd',
                  HELPCTX(terminal_decom),
                  conf_checkbox_handler, I(CONF_dec_om));
    ctrl_checkbox(s, "收到 LF 时自动补 CR", 'r',
                  HELPCTX(terminal_lfhascr),
                  conf_checkbox_handler, I(CONF_lfhascr));
    ctrl_checkbox(s, "收到 CR 时自动补 LF", 'f',
                  HELPCTX(terminal_crhaslf),
                  conf_checkbox_handler, I(CONF_crhaslf));
    ctrl_checkbox(s, "使用背景颜色清除屏幕(E)", 'e',
                  HELPCTX(terminal_bce),
                  conf_checkbox_handler, I(CONF_bce));
    ctrl_checkbox(s, "启用闪烁文本(N)", 'n',
                  HELPCTX(terminal_blink),
                  conf_checkbox_handler, I(CONF_blinktext));
    ctrl_editbox(s, "^E 的应答内容(S)：", 's', 100,
                 HELPCTX(terminal_answerback),
                 conf_editbox_handler, I(CONF_answerback), ED_STR);

    s = ctrl_getset(b, "终端", "ldisc", "行规程选项");
    ctrl_radiobuttons(s, "本地回显(L)：", 'l', 3,
                      HELPCTX(terminal_localecho),
                      conf_radiobutton_handler,I(CONF_localecho),
                      "自动", I(AUTO),
                      "强制开", I(FORCE_ON),
                      "强制关", I(FORCE_OFF));
    ctrl_radiobuttons(s, "本地行编辑(T)：", 't', 3,
                      HELPCTX(terminal_localedit),
                      conf_radiobutton_handler,I(CONF_localedit),
                      "自动", I(AUTO),
                      "强制开", I(FORCE_ON),
                      "强制关", I(FORCE_OFF));

    s = ctrl_getset(b, "终端", "printing", "远程控制打印");
    ctrl_combobox(s, "用于发送 ANSI 打印机输出的打印机(P)：", 'p', 100,
                  HELPCTX(terminal_printing),
                  printerbox_handler, P(NULL), P(NULL));

    /*
     * The Terminal/Keyboard panel.
     */
    ctrl_settitle(b, "终端/键盘",
                  "按键效果设置");

    s = ctrl_getset(b, "终端/键盘", "mappings",
                    "更改以下按键发送的序列：");
    ctrl_radiobuttons(s, "Backspace（退格）键", 'b', 2,
                      HELPCTX(keyboard_backspace),
                      conf_radiobutton_bool_handler,
                      I(CONF_bksp_is_delete),
                      "Control-H", I(0), "Control-? (127)", I(1));
    ctrl_radiobuttons(s, "Home 和 End 键", 'e', 2,
                      HELPCTX(keyboard_homeend),
                      conf_radiobutton_bool_handler,
                      I(CONF_rxvt_homeend),
                      "标准", I(false), "rxvt", I(true));
    ctrl_radiobuttons(s, "功能键与小键盘", 'f', 4,
                      HELPCTX(keyboard_funkeys),
                      conf_radiobutton_handler,
                      I(CONF_funky_type),
                      "ESC[n~", I(FUNKY_TILDE),
                      "Linux", I(FUNKY_LINUX),
                      "Xterm R6", I(FUNKY_XTERM),
                      "VT400", I(FUNKY_VT400),
                      "VT100+", I(FUNKY_VT100P),
                      "SCO", I(FUNKY_SCO),
                      "Xterm 216+", I(FUNKY_XTERM_216));
    ctrl_radiobuttons(s, "Shift/Ctrl/Alt 配合方向键(W)", 'w', 2,
                      HELPCTX(keyboard_sharrow),
                      conf_radiobutton_handler,
                      I(CONF_sharrow_type),
                      "Ctrl 切换应用模式", I(SHARROW_APPLICATION),
                      "xterm 风格位图", I(SHARROW_BITMAP));

    s = ctrl_getset(b, "终端/键盘", "appkeypad",
                    "小键盘应用模式设置：");
    ctrl_radiobuttons(s, "光标键初始状态(R)：", 'r', 3,
                      HELPCTX(keyboard_appcursor),
                      conf_radiobutton_bool_handler,
                      I(CONF_app_cursor),
                      "常规", I(0), "应用", I(1));
    ctrl_radiobuttons(s, "数字小键盘初始状态(N)：", 'n', 3,
                      HELPCTX(keyboard_appkeypad),
                      numeric_keypad_handler, P(NULL),
                      "常规", I(0), "应用", I(1), "NetHack", I(2));

    /*
     * The Terminal/Keyboard/FKeys panel (cn 2026-11-26).
     *
     * 本地 F1-F12 绑定随会话保存。每个键一个下拉框，列出「未绑定」与
     * 可绑定的动作；与上面的「按键发送的序列」语义相反（那里是发给
     * 远程的字节，这里是本地拦下来做菜单动作），因此单独一页。
     * 绑定值本身在 putty.h 的 CN_FKEY_* 编码里，存进 Conf 的整数键，
     * window.c 的 cn_try_local_fkey 运行时读出来翻译成菜单命令 ID。
     */
    ctrl_settitle(b, "终端/键盘/快捷键", "本地功能键绑定");

    {
        static const struct { int key; const char *label; } fkeys[12] = {
            { CONF_fkey_f1,  "F1" },  { CONF_fkey_f2,  "F2" },
            { CONF_fkey_f3,  "F3" },  { CONF_fkey_f4,  "F4" },
            { CONF_fkey_f5,  "F5" },  { CONF_fkey_f6,  "F6" },
            { CONF_fkey_f7,  "F7" },  { CONF_fkey_f8,  "F8" },
            { CONF_fkey_f9,  "F9" },  { CONF_fkey_f10, "F10" },
            { CONF_fkey_f11, "F11" }, { CONF_fkey_f12, "F12" },
        };
        s = ctrl_getset(b, "终端/键盘/快捷键", "bindings",
                        "纯 F1-F12 键在本地执行以下动作（Alt+F 仍发送给远程）：");
        ctrl_columns(s, 2, 50, 50);
        for (int i = 0; i < 12; i++) {
            dlgcontrol *c = ctrl_droplist(s, fkeys[i].label, NO_SHORTCUT, 100,
                                          HELPCTX(no_help),
                                          cn_fkey_handler,
                                          I(fkeys[i].key));
            c->column = i % 2;
        }
        ctrl_columns(s, 1, 100);
    }

    /*
     * The Terminal/Bell panel.
     */
    ctrl_settitle(b, "终端/响铃",
                  "终端响铃设置");

    s = ctrl_getset(b, "终端/响铃", "style", "设置响铃方式");
    ctrl_radiobuttons(s, "响铃时执行的动作(B)：", 'b', 1,
                      HELPCTX(bell_style),
                      conf_radiobutton_handler, I(CONF_beep),
                      "无 (禁用响铃)", I(BELL_DISABLED),
                      "使用系统默认警告声音", I(BELL_DEFAULT),
                      "可视响铃 (闪动窗口)", I(BELL_VISUAL));

    s = ctrl_getset(b, "终端/响铃", "overload",
                    "控制响铃过载行为");
    ctrl_checkbox(s, "大量重复响铃时临时禁用响铃(D)", 'd',
                  HELPCTX(bell_overload),
                  conf_checkbox_handler, I(CONF_bellovl));
    ctrl_editbox(s, "判定为过度响铃的次数(M)：", 'm', 20,
                 HELPCTX(bell_overload),
                 conf_editbox_handler, I(CONF_bellovl_n), ED_INT);

    static const struct conf_editbox_handler_type conf_editbox_tickspersec = {
        .type = EDIT_FIXEDPOINT, .denominator = TICKSPERSEC};

    ctrl_editbox(s, "判定时间窗口（秒）(T)：", 't', 20,
                 HELPCTX(bell_overload),
                 conf_editbox_handler, I(CONF_bellovl_t),
                 CP(&conf_editbox_tickspersec));
    ctrl_text(s, "静默数秒后自动重新启用响铃。",
              HELPCTX(bell_overload));
    ctrl_editbox(s, "重新启用前需静默的秒数(S)：", 's', 20,
                 HELPCTX(bell_overload),
                 conf_editbox_handler, I(CONF_bellovl_s),
                 CP(&conf_editbox_tickspersec));

    /*
     * The Terminal/Features panel.
     */
    ctrl_settitle(b, "终端/特性",
                  "启用／禁用高级终端特性");

    s = ctrl_getset(b, "终端/特性", "main", NULL);
    ctrl_checkbox(s, "禁用应用光标键模式(U)", 'u',
                  HELPCTX(features_application),
                  conf_checkbox_handler, I(CONF_no_applic_c));
    ctrl_checkbox(s, "禁用应用小键盘模式(K)", 'k',
                  HELPCTX(features_application),
                  conf_checkbox_handler, I(CONF_no_applic_k));
    ctrl_checkbox(s, "禁用 xterm 风格的鼠标上报", 'x',
                  HELPCTX(features_mouse),
                  conf_checkbox_handler, I(CONF_no_mouse_rep));
    ctrl_checkbox(s, "禁止远端调整终端大小(S)", 's',
                  HELPCTX(features_resize),
                  conf_checkbox_handler,
                  I(CONF_no_remote_resize));
    ctrl_checkbox(s, "禁止切换到备用终端屏幕(W)", 'w',
                  HELPCTX(features_altscreen),
                  conf_checkbox_handler, I(CONF_no_alt_screen));
    ctrl_checkbox(s, "禁止远端控制修改窗口标题(T)", 't',
                  HELPCTX(features_retitle),
                  conf_checkbox_handler,
                  I(CONF_no_remote_wintitle));
    ctrl_radiobuttons(s, "对远端标题查询的响应（安全相关）(Q)：", 'q', 3,
                      HELPCTX(features_qtitle),
                      conf_radiobutton_handler,
                      I(CONF_remote_qtitle_action),
                      "无", I(TITLE_NONE),
                      "空字符串", I(TITLE_EMPTY),
                      "窗口标题", I(TITLE_REAL));
    ctrl_checkbox(s, "禁止远端清空回滚缓冲区(E)", 'e',
                  HELPCTX(features_clearscroll),
                  conf_checkbox_handler,
                  I(CONF_no_remote_clearscroll));
    ctrl_checkbox(s, "禁止服务端发送 ^? 时执行破坏性退格(B)",'b',
                  HELPCTX(features_dbackspace),
                  conf_checkbox_handler, I(CONF_no_dbackspace));
    ctrl_checkbox(s, "禁止远端控制字符集配置(R)",
                  'r', HELPCTX(features_charset), conf_checkbox_handler,
                  I(CONF_no_remote_charset));
    ctrl_checkbox(s, "禁用阿拉伯文字形整形(L)",
                  'l', HELPCTX(features_arabicshaping), conf_checkbox_handler,
                  I(CONF_no_arabicshaping));
    ctrl_checkbox(s, "禁用双向文本显示(D)",
                  'd', HELPCTX(features_bidi), conf_checkbox_handler,
                  I(CONF_no_bidi));
    ctrl_checkbox(s, "禁用括号粘贴模式(P)",
                  'p', HELPCTX(features_bracketed_paste), conf_checkbox_handler,
                  I(CONF_no_bracketed_paste));

    /*
     * The Window panel.
     */
    str = dupprintf("%s 窗口设置", appname);
    ctrl_settitle(b, "窗口", str);
    sfree(str);

    backvt = backend_vt_from_proto(protocol);
    if (backvt)
        resize_forbidden = (backvt->flags & BACKEND_RESIZE_FORBIDDEN);

    if (!resize_forbidden || !midsession) {
        s = ctrl_getset(b, "窗口", "size", "设置窗口大小");
        ctrl_columns(s, 2, 50, 50);
        c = ctrl_editbox(s, "列(M)", 'm', 100,
                         HELPCTX(window_size),
                         conf_editbox_handler, I(CONF_width), ED_INT);
        c->column = 0;
        c = ctrl_editbox(s, "行(R)", 'r', 100,
                         HELPCTX(window_size),
                         conf_editbox_handler, I(CONF_height),ED_INT);
        c->column = 1;
        ctrl_columns(s, 1, 100);
    }

    s = ctrl_getset(b, "窗口", "scrollback",
                    "设置窗口回滚缓冲区");
    ctrl_editbox(s, "回滚行数(S)", 's', 50,
                 HELPCTX(window_scrollback),
                 conf_editbox_handler, I(CONF_savelines), ED_INT);
    ctrl_checkbox(s, "显示滚动条(D)", 'd',
                  HELPCTX(window_scrollback),
                  conf_checkbox_handler, I(CONF_scrollbar));
    ctrl_checkbox(s, "按键时清空回滚缓冲区(K)", 'k',
                  HELPCTX(window_scrollback),
                  conf_checkbox_handler, I(CONF_scroll_on_key));
    ctrl_checkbox(s, "有显示输出时重置回滚缓冲区(P)", 'p',
                  HELPCTX(window_scrollback),
                  conf_checkbox_handler, I(CONF_scroll_on_disp));
    ctrl_checkbox(s, "把被清除的文本移入回滚缓冲区(E)", 'e',
                  HELPCTX(window_erased),
                  conf_checkbox_handler,
                  I(CONF_erase_to_scrollback));

    /*
     * The Window/Appearance panel.
     */
    str = dupprintf("配置 %s 窗口外观", appname);
    ctrl_settitle(b, "窗口/外观", str);
    sfree(str);

    s = ctrl_getset(b, "窗口/外观", "cursor",
                    "调整光标的使用方式");
    /*
     * cn: 「光标外观：」不再单独占一行（2026-12-07）。标签行白占 9 DU，
     * 本页正是被这一行顶到全局按钮行上的；组框标题「调整光标的使用
     * 方式」已经说明这三个选项是什么，去掉标签不影响理解。
     */
    ctrl_radiobuttons(s, NULL, NO_SHORTCUT, 3,
                      HELPCTX(appearance_cursor),
                      conf_radiobutton_handler,
                      I(CONF_cursor_type),
                      "显示块(L)", 'l', I(CURSOR_BLOCK),
                      "下划线(U)", 'u', I(CURSOR_UNDERLINE),
                      "垂直线(V)", 'v', I(CURSOR_VERTICAL_LINE));
    ctrl_checkbox(s, "光标闪烁(B)", 'b',
                  HELPCTX(appearance_cursor),
                  conf_checkbox_handler, I(CONF_blink_cur));

    s = ctrl_getset(b, "窗口/外观", "font",
                    "字体设置");
    ctrl_fontsel(s, "终端窗口使用的字体(N)", 'n',
                 HELPCTX(appearance_font),
                 conf_fontsel_handler, I(CONF_font));

    s = ctrl_getset(b, "窗口/外观", "mouse",
                    "调整鼠标指针的使用方式");
    ctrl_checkbox(s, "在窗口中输入时隐藏鼠标指针(P)", 'p',
                  HELPCTX(appearance_hidemouse),
                  conf_checkbox_handler, I(CONF_hide_mouseptr));

    s = ctrl_getset(b, "窗口/外观", "border",
                    "调整窗口边框");
    ctrl_editbox(s, "文本与窗口边界的距离(E)：", 'e', 20,
                 HELPCTX(appearance_border),
                 conf_editbox_handler,
                 I(CONF_window_border), ED_INT);

    /*
     * The Window/Behaviour panel.
     */
    str = dupprintf("配置 %s 窗口行为", appname);
    ctrl_settitle(b, "窗口/行为", str);
    sfree(str);

    s = ctrl_getset(b, "窗口/行为", "title",
                    "调整窗口标题行为");
    {
        dlgcontrol *cn_wt = ctrl_editbox(
            s, "窗口标题(T)：", 't', 100,
            HELPCTX(appearance_title),
            conf_editbox_handler, I(CONF_wintitle), ED_STR);
        cn_wt->editbox.cn_cue = "默认为：主机名/IP地址：端口号";
    }
    ctrl_checkbox(s, "窗口标题与图标标题分别设置(I)", 'i',
                  HELPCTX(appearance_title),
                  conf_checkbox_handler,
                  I(CHECKBOX_INVERT | CONF_win_name_always));

    s = ctrl_getset(b, "窗口/行为", "main", NULL);
    ctrl_checkbox(s, "关闭窗口前给出警告(W)", 'w',
                  HELPCTX(behaviour_closewarn),
                  conf_checkbox_handler, I(CONF_warn_on_close));

    /*
     * The Window/Translation panel.
     */
    ctrl_settitle(b, "窗口/转换",
                  "字符集转换设置");

    s = ctrl_getset(b, "窗口/转换", "trans",
                    "字符集转换");
    ctrl_combobox(s, "远程字符集(R)：",
                  'r', 100, HELPCTX(translation_codepage),
                  codepage_handler, P(NULL), P(NULL));

    s = ctrl_getset(b, "窗口/转换", "tweaks", NULL);
    ctrl_checkbox(s, "将 CJK 宽度歧义字符按全角处理(W)", 'w',
                  HELPCTX(translation_cjk_ambig_wide),
                  conf_checkbox_handler, I(CONF_cjk_ambig_wide));

    str = dupprintf("调整 %s 如何绘制线条字符", appname);
    s = ctrl_getset(b, "窗口/转换", "linedraw", str);
    sfree(str);
    ctrl_radiobuttons(
        s, "线条绘制字符处理：", NO_SHORTCUT,1,
        HELPCTX(translation_linedraw),
        conf_radiobutton_handler, I(CONF_vtmode),
        "使用 Unicode 线条绘制码位(U)",'u',I(VT_UNICODE),
        "简单线条绘制（+、- 和 |）(P)",'p',I(VT_POORMAN));
    ctrl_checkbox(s, "复制粘贴时用 lqqqk 等 ASCII 字符表示线条绘制字符(D)",'d',
                  HELPCTX(selection_linedraw),
                  conf_checkbox_handler, I(CONF_rawcnp));
    ctrl_checkbox(s, "即使在 UTF-8 模式下也启用 VT100 线条绘制",'8',
                  HELPCTX(translation_utf8linedraw),
                  conf_checkbox_handler, I(CONF_utf8linedraw));

    /*
     * The Window/Selection panel.
     */
    ctrl_settitle(b, "窗口/选择", "复制粘贴设置");

    s = ctrl_getset(b, "窗口/选择", "mouse",
                    "鼠标使用设置");
    ctrl_checkbox(s, "按 Shift 时覆盖应用程序对鼠标的控制(P)", 'p',
                  HELPCTX(selection_shiftdrag),
                  conf_checkbox_handler, I(CONF_mouse_override));
    ctrl_radiobuttons(s,
                      "默认选择模式（按 Alt 拖动则使用另一种模式）：",
                      NO_SHORTCUT, 2,
                      HELPCTX(selection_rect),
                      conf_radiobutton_bool_handler,
                      I(CONF_rect_select),
                      "常规(N)", 'n', I(false),
                      "矩形框(R)", 'r', I(true));

    s = ctrl_getset(b, "窗口/选择", "clipboards",
                    "为复制／粘贴操作指定剪贴板");
    ctrl_checkbox(s, "自动复制选择的文本到："
                  CLIPNAME_EXPLICIT_OBJECT,
                  NO_SHORTCUT, HELPCTX(selection_autocopy),
                  conf_checkbox_handler, I(CONF_mouseautocopy));
    clipboard_control(s, "鼠标粘贴动作：", NO_SHORTCUT, 60,
                      HELPCTX(selection_clipactions),
                      CONF_mousepaste, CONF_mousepaste_custom);
    clipboard_control(s, "{Ctrl,Shift} + Ins:", NO_SHORTCUT, 60,
                      HELPCTX(selection_clipactions),
                      CONF_ctrlshiftins, CONF_ctrlshiftins_custom);
    clipboard_control(s, "Ctrl + Shift + {C,V}:", NO_SHORTCUT, 60,
                      HELPCTX(selection_clipactions),
                      CONF_ctrlshiftcv, CONF_ctrlshiftcv_custom);

    s = ctrl_getset(b, "窗口/选择", "paste",
                    "控制从剪贴板向终端粘贴文本");
    ctrl_checkbox(s, "允许粘贴文本中包含控制字符",
                  NO_SHORTCUT, HELPCTX(selection_pastectrl),
                  conf_checkbox_handler, I(CONF_paste_controls));

    /*
     * The Window/Selection/Copy panel.
     */
    ctrl_settitle(b, "窗口/选择/复制",
                  "从终端复制到剪贴板的设置");

    s = ctrl_getset(b, "窗口/选择/复制", "charclass",
                    "按类归组的字符类别");
    ccd = (struct charclass_data *)
        ctrl_alloc(b, sizeof(struct charclass_data));
    ccd->listbox = ctrl_listbox(s, "字符类别(E)：", 'e',
                                HELPCTX(copy_charclasses),
                                charclass_handler, P(ccd));
    ccd->listbox->listbox.multisel = 1;
    ccd->listbox->listbox.ncols = 4;
    ccd->listbox->listbox.percentages = snewn(4, int);
    ccd->listbox->listbox.percentages[0] = 15;
    ccd->listbox->listbox.percentages[1] = 25;
    ccd->listbox->listbox.percentages[2] = 20;
    ccd->listbox->listbox.percentages[3] = 40;
    ctrl_columns(s, 2, 67, 33);
    ccd->editbox = ctrl_editbox(s, "设为类别(T)：", 't', 50,
                                HELPCTX(copy_charclasses),
                                charclass_handler, P(ccd), P(NULL));
    ccd->editbox->column = 0;
    ccd->button = ctrl_pushbutton(s, "设置(S)", 's',
                                  HELPCTX(copy_charclasses),
                                  charclass_handler, P(ccd));
    ccd->button->column = 1;
    ctrl_columns(s, 1, 100);

    /*
     * The Window/Colours panel.
     */
    ctrl_settitle(b, "窗口/颜色", "颜色使用设置");

    s = ctrl_getset(b, "窗口/颜色", "general",
                    "颜色使用的通用选项");
    ctrl_checkbox(s, "允许终端指定 ANSI 颜色", 'i',
                  HELPCTX(colours_ansi),
                  conf_checkbox_handler, I(CONF_ansi_colour));
    ctrl_checkbox(s, "允许终端使用 xterm 256 色模式", '2',
                  HELPCTX(colours_xterm256), conf_checkbox_handler,
                  I(CONF_xterm_256_colour));
    ctrl_checkbox(s, "允许终端使用 24 位真彩色", '4',
                  HELPCTX(colours_truecolour), conf_checkbox_handler,
                  I(CONF_true_colour));
    ctrl_radiobuttons(s, "通过更改以下项显示粗体文字(B)：", 'b', 3,
                      HELPCTX(colours_bold),
                      conf_radiobutton_handler, I(CONF_bold_style),
                      "字体", I(BOLD_STYLE_FONT),
                      "颜色", I(BOLD_STYLE_COLOUR),
                      "两者", I(BOLD_STYLE_FONT | BOLD_STYLE_COLOUR));

    str = dupprintf("调整 %s 显示的精确颜色", appname);
    s = ctrl_getset(b, "窗口/颜色", "adjust", str);
    sfree(str);
    /*
     * cn: 原来这里还有一行「选择列表中的颜色，然后点击“修改”按钮…」
     * 的操作提示，占两行高度，把右下角的「修改 / 从 MobaXterm 导入」
     * 按钮顶到全局按钮行上（2026-12-05 主人截图反馈）。列表标签
     * 「选择颜色进行修改」已经表达同一意思，删掉提示腾出空间。
     */
    ctrl_columns(s, 2, 67, 33);
    cd = (struct colour_data *)ctrl_alloc(b, sizeof(struct colour_data));
    cd->listbox = ctrl_listbox(s, "选择颜色进行修改(U)：", 'u',
                               HELPCTX(colours_config), colour_handler, P(cd));
    cd->listbox->column = 0;
    cd->listbox->listbox.height = 7;
    c = ctrl_text(s, "RGB 值：", HELPCTX(colours_config));
    c->column = 1;
    cd->redit = ctrl_editbox(s, "红(R)", 'r', 50, HELPCTX(colours_config),
                             colour_handler, P(cd), P(NULL));
    cd->redit->column = 1;
    cd->gedit = ctrl_editbox(s, "绿(N)", 'n', 50, HELPCTX(colours_config),
                             colour_handler, P(cd), P(NULL));
    cd->gedit->column = 1;
    cd->bedit = ctrl_editbox(s, "蓝(E)", 'e', 50, HELPCTX(colours_config),
                             colour_handler, P(cd), P(NULL));
    cd->bedit->column = 1;
    cd->button = ctrl_pushbutton(s, "修改(M)", 'm', HELPCTX(colours_config),
                                 colour_handler, P(cd));
    cd->button->column = 1;
    c = ctrl_pushbutton(s, "从 MobaXterm 导入(O)", 'o',
                        HELPCTX(colours_config), moba_import_handler,
                        P(cd));
    c->column = 1;
    ctrl_columns(s, 1, 100);

    /*
     * cn: The Window/Highlight panel（终端语法高亮，2026-12-05）。
     *
     * 两个启用开关与规则的增删改排序。匹配与绘制在
     * terminal/cn-highlight.c 与 terminal.c，按行编辑在
     * cn_hl_rules_*，导入配色在 windows/cn-moba-palette.c。
     *
     * 不包在 midsession 判断里：会话进行中改规则由 term_reconfig 接住，
     * 规则变了就重建匹配器并整屏重画。
     */
    ctrl_settitle(b, "窗口/高亮", "语法高亮设置");

    s = ctrl_getset(b, "窗口/高亮", "general", "语法高亮的通用选项");
    ctrl_checkbox(s, "启用语法高亮(H)", 'h',
                  HELPCTX(no_help), conf_checkbox_handler,
                  I(CONF_hl_enable));
    ctrl_checkbox(s, "在全屏程序（备用屏幕）中也启用(F)", 'f',
                  HELPCTX(no_help), conf_checkbox_handler,
                  I(CONF_hl_alt_screen));
    /*
     * cn: 说明压成一行（2026-12-07 主人截图：底部按钮压到全局按钮行）。
     * 整词/大小写等细节下方复选框已有对应项，这里只留匹配顺序与正则
     * 语法两条要点，折行后正好一行。
     */
    ctrl_text(s, "每行一条，先命中优先；正则用 PCRE2 语法",
              HELPCTX(no_help));

    s = ctrl_getset(b, "窗口/高亮", "rules", "高亮规则");
    struct hl_data *hd = (struct hl_data *)ctrl_alloc(b, sizeof(*hd));

    /*
     * cn: 「上移 / 下移」放到规则列表右侧竖排（2026-12-07）。原来它们
     * 和「恢复默认」占满一整行，把整页顶到全局按钮行上。列表占 82%
     * 宽，右侧 18% 放两个按钮，纵向落在列表高度之内，不再单独占行。
     */
    ctrl_columns(s, 2, 82, 18);
    hd->listbox = ctrl_listbox(s, "规则(L)：", 'l',
                               HELPCTX(no_help), hl_handler, P(hd));
    /*
     * cn: 必须显式限定在左列。ctrl_new 默认让控件横跨整套列（这里是 2
     * 列），不限定的话列表会吃满整行，右侧两个按钮就被推到列表下方，
     * 页面反而更高（2026-12-07 主人截图）。
     */
    hd->listbox->column = 0;
    hd->listbox->listbox.height = 4;
    hd->listbox->listbox.ncols = 3;
    hd->listbox->listbox.percentages = snewn(3, int);
    hd->listbox->listbox.percentages[0] = 45;
    hd->listbox->listbox.percentages[1] = 22;
    hd->listbox->listbox.percentages[2] = 33;
    hd->listbox->listbox.hscroll = false;
    hd->upbutton = ctrl_pushbutton(s, "上移", NO_SHORTCUT,
                                   HELPCTX(no_help), hl_handler, P(hd));
    hd->upbutton->column = 1;
    hd->downbutton = ctrl_pushbutton(s, "下移", NO_SHORTCUT,
                                     HELPCTX(no_help), hl_handler, P(hd));
    hd->downbutton->column = 1;
    ctrl_columns(s, 1, 100);

    /*
     * 两个输入框各占整行，标签与输入框同行（标签占 55% 的宽度，
     * 最长的「匹配内容(P)：」也放得下）。
     */
    hd->pattern = ctrl_editbox(s, "匹配内容(P)：", 'p', 45,
                               HELPCTX(no_help), hl_handler,
                               P(hd), P(NULL));
    hd->colour = ctrl_droplist(s, "颜色(C)：", 'c', 45,
                               HELPCTX(no_help), hl_handler, P(hd));
    ctrl_columns(s, 3, 34, 33, 33);
    {
        /* 五个开关；顺序与 hl_flag_bits 一致 */
        static const char *const labels[5] = {
            "正则(X)", "区分大小写(K)", "整词匹配(W)", "加粗(B)",
            "下划线(U)",
        };
        static const char keys[5] = { 'x', 'k', 'w', 'b', 'u' };
        int i;

        for (i = 0; i < 5; i++) {
            hd->flags[i] = ctrl_checkbox(s, labels[i], keys[i],
                                         HELPCTX(no_help), hl_handler,
                                         P(hd));
            hd->flags[i]->column = i % 3;
        }
    }
    /*
     * cn: 四个动作按钮并成一行（添加 / 修改 / 删除 / 恢复默认）。
     * 「上移 / 下移」已经在列表右侧，这里不再需要第二行按钮 —— 正是
     * 那一行把整页顶到全局按钮行上的。最后一列放宽，容下「恢复默认(T)」。
     */
    ctrl_columns(s, 1, 100);
    ctrl_columns(s, 4, 20, 20, 20, 40);
    hd->addbutton = ctrl_pushbutton(s, "添加(A)", 'a',
                                    HELPCTX(no_help), hl_handler, P(hd));
    hd->addbutton->column = 0;
    hd->modbutton = ctrl_pushbutton(s, "修改(M)", 'm',
                                    HELPCTX(no_help), hl_handler, P(hd));
    hd->modbutton->column = 1;
    hd->rembutton = ctrl_pushbutton(s, "删除(R)", 'r',
                                    HELPCTX(no_help), hl_handler, P(hd));
    hd->rembutton->column = 2;
    hd->defbutton = ctrl_pushbutton(s, "恢复默认(T)", 't',
                                    HELPCTX(no_help), hl_handler, P(hd));
    hd->defbutton->column = 3;
    ctrl_columns(s, 1, 100);

    /*
     * The Connection panel. This doesn't show up if we're in a
     * non-network utility such as pterm. We tell this by being
     * passed a protocol < 0.
     */
    if (protocol >= 0) {
        ctrl_settitle(b, "连接", "连接设置");

        s = ctrl_getset(b, "连接", "keepalive",
                        "通过发送空包保持会话活跃");
        ctrl_editbox(s, "空包发送时间间隔(秒，0 表示关闭)(K)：", 'k', 20,
                     HELPCTX(connection_keepalive),
                     conf_editbox_handler, I(CONF_ping_interval), ED_INT);

        if (!midsession) {
            s = ctrl_getset(b, "连接", "tcp",
                            "底层 TCP 连接选项");
            ctrl_checkbox(s, "禁用 Nagle 算法（TCP_NODELAY 选项）",
                          'n', HELPCTX(connection_nodelay),
                          conf_checkbox_handler,
                          I(CONF_tcp_nodelay));
            ctrl_checkbox(s, "启用 TCP 保活（SO_KEEPALIVE 选项）",
                          'p', HELPCTX(connection_tcpkeepalive),
                          conf_checkbox_handler,
                          I(CONF_tcp_keepalives));
#ifndef NO_IPV6
            s = ctrl_getset(b, "连接", "ipversion",
                            "IP 协议版本");
            ctrl_radiobuttons(s, NULL, NO_SHORTCUT, 3,
                              HELPCTX(connection_ipversion),
                              conf_radiobutton_handler,
                              I(CONF_addressfamily),
                              "自动(U)", 'u', I(ADDRTYPE_UNSPEC),
                              "IPv4", '4', I(ADDRTYPE_IPV4),
                              "IPv6", '6', I(ADDRTYPE_IPV6));
#endif

            {
                const char *label = backend_vt_from_proto(PROT_SSH) ?
                    "远程主机的逻辑名称（例如用于查找 SSH 主机密钥）(M)：" :
                    "远程主机的逻辑名称(M)：";
                s = ctrl_getset(b, "连接", "identity",
                                "远程主机的逻辑名称");
                ctrl_editbox(s, label, 'm', 100,
                             HELPCTX(connection_loghost),
                             conf_editbox_handler, I(CONF_loghost), ED_STR);
            }

            s = ctrl_getset(b, "连接", "hooks",
                            "连接事件发生时运行的命令");
            ctrl_editbox(s, "连接前运行命令(B)", 'b', 100,
                         HELPCTX(connection_pre_hook),
                         conf_editbox_handler, I(CONF_pre_connect_command), ED_STR);
        }

        /*
         * A sub-panel Connection/Data, containing options that
         * decide on data to send to the server.
         */
        if (!midsession) {
            ctrl_settitle(b, "连接/数据", "传送到服务器的数据");

            s = ctrl_getset(b, "连接/数据", "login",
                            "登录信息");
            ctrl_editbox(s, "自动登录用户名(U)：", 'u', 50,
                         HELPCTX(connection_username),
                         conf_editbox_handler, I(CONF_username), ED_STR);
            {
                /* We assume the local username is sufficiently stable
                 * to include on the dialog box. */
                char *user = get_username();
                char *userlabel = dupprintf("使用系统用户名 (%s)",
                                            user ? user : "");
                sfree(user);
                ctrl_radiobuttons(s, "未指定用户名时(N)：", 'n', 4,
                                  HELPCTX(connection_username_from_env),
                                  conf_radiobutton_bool_handler,
                                  I(CONF_username_from_env),
                                  "提示", I(false),
                                  userlabel, I(true));
                sfree(userlabel);
            }

            s = ctrl_getset(b, "连接/数据", "term",
                            "终端信息");
            ctrl_editbox(s, "终端类型字符串(T)：", 't', 50,
                         HELPCTX(connection_termtype),
                         conf_editbox_handler, I(CONF_termtype), ED_STR);
            ctrl_editbox(s, "终端速度(S)：", 's', 50,
                         HELPCTX(connection_termspeed),
                         conf_editbox_handler, I(CONF_termspeed), ED_STR);

            s = ctrl_getset(b, "连接/数据", "env",
                            "环境变量");
            ctrl_columns(s, 2, 80, 20);
            ed = (struct environ_data *)
                ctrl_alloc(b, sizeof(struct environ_data));
            ed->varbox = ctrl_editbox(s, "变量(V)：", 'v', 60,
                                      HELPCTX(telnet_environ),
                                      environ_handler, P(ed), P(NULL));
            ed->varbox->column = 0;
            ed->valbox = ctrl_editbox(s, "值(L)：", 'l', 60,
                                      HELPCTX(telnet_environ),
                                      environ_handler, P(ed), P(NULL));
            ed->valbox->column = 0;
            ed->addbutton = ctrl_pushbutton(s, "添加(D)", 'd',
                                            HELPCTX(telnet_environ),
                                            environ_handler, P(ed));
            ed->addbutton->column = 1;
            ed->rembutton = ctrl_pushbutton(s, "删除(R)", 'r',
                                            HELPCTX(telnet_environ),
                                            environ_handler, P(ed));
            ed->rembutton->column = 1;
            ctrl_columns(s, 1, 100);
            ed->listbox = ctrl_listbox(s, NULL, NO_SHORTCUT,
                                       HELPCTX(telnet_environ),
                                       environ_handler, P(ed));
            ed->listbox->listbox.height = 3;
            ed->listbox->listbox.ncols = 2;
            ed->listbox->listbox.percentages = snewn(2, int);
            ed->listbox->listbox.percentages[0] = 30;
            ed->listbox->listbox.percentages[1] = 70;
        }

    }

    if (!midsession) {
        /*
         * The Connection/Proxy panel.
         */
        ctrl_settitle(b, "连接/代理",
                      "代理使用设置");

        s = ctrl_getset(b, "连接/代理", "basics", NULL);
        c = ctrl_droplist(s, "代理类型(T)：", 't', 70,
                          HELPCTX(proxy_type), proxy_type_handler, I(0));
        ctrl_columns(s, 2, 80, 20);
        c = ctrl_editbox(s, "代理主机名(Y)", 'y', 100,
                         HELPCTX(proxy_main),
                         conf_editbox_handler,
                         I(CONF_proxy_host), ED_STR);
        c->column = 0;
        c = ctrl_editbox(s, "端口(P)", 'p', 100,
                         HELPCTX(proxy_main),
                         conf_editbox_handler,
                         I(CONF_proxy_port),
                         ED_INT);
        c->column = 1;
        ctrl_columns(s, 1, 100);
        ctrl_editbox(s, "排除的主机／IP(E)", 'e', 100,
                     HELPCTX(proxy_exclude),
                     conf_editbox_handler,
                     I(CONF_proxy_exclude_list), ED_STR);
        ctrl_checkbox(s, "本地连接也考虑使用代理(X)", 'x',
                      HELPCTX(proxy_exclude),
                      conf_checkbox_handler,
                      I(CONF_even_proxy_localhost));
        ctrl_radiobuttons(s, "在代理端进行 DNS 域名解析：", 'd', 3,
                          HELPCTX(proxy_dns),
                          conf_radiobutton_handler,
                          I(CONF_proxy_dns),
                          "否", I(FORCE_OFF),
                          "自动", I(AUTO),
                          "是", I(FORCE_ON));
        ctrl_editbox(s, "用户名(U)：", 'u', 60,
                     HELPCTX(proxy_auth),
                     conf_editbox_handler,
                     I(CONF_proxy_username), ED_STR);
        c = ctrl_editbox(s, "密码(W)：", 'w', 60,
                         HELPCTX(proxy_auth),
                         conf_editbox_handler,
                         I(CONF_proxy_password), ED_STR);
        c->editbox.password = true;
        ctrl_editbox(s, "发送给代理的命令（仅部分代理类型）(M)", 'm', 100,
                     HELPCTX(proxy_command),
                     conf_editbox_handler,
                     I(CONF_proxy_telnet_command), ED_STR);

        ctrl_radiobuttons(s, "在终端窗口"
                          "输出代理诊断信息(R)", 'r', 5,
                          HELPCTX(proxy_logging),
                          conf_radiobutton_handler,
                          I(CONF_proxy_log_to_term),
                          "否", I(FORCE_OFF),
                          "是", I(FORCE_ON),
                          "仅限会话开始前", I(AUTO));
    }

    /*
     * Each per-protocol configuration GUI panel is conditionally
     * displayed. We don't display it if this binary doesn't contain a
     * backend for its protocol at all; we don't display it if we're
     * already in mid-session with a different protocol selected; and
     * even if we _do_ have this protocol selected, we don't display
     * the panel if the protocol doesn't permit any mid-session
     * reconfiguration anyway.
     */

#define DISPLAY_RECONFIGURABLE_PROTOCOL(which_proto) \
    (backend_vt_from_proto(which_proto) && \
     (!midsession || protocol == (which_proto)))
#define DISPLAY_NON_RECONFIGURABLE_PROTOCOL(which_proto) \
    (backend_vt_from_proto(which_proto) && !midsession)

    if (DISPLAY_RECONFIGURABLE_PROTOCOL(PROT_SSH) ||
        DISPLAY_RECONFIGURABLE_PROTOCOL(PROT_SSHCONN)) {
        /*
         * The Connection/SSH panel.
         */
        ctrl_settitle(b, "连接/SSH",
                      "SSH 连接设置");

        /* SSH-1 or connection-sharing downstream */
        if (midsession && (protcfginfo == 1 || protcfginfo == -1)) {
            s = ctrl_getset(b, "连接/SSH", "disclaimer", NULL);
            ctrl_text(s, "此面板上的任何设置都不能在会话进行中更改；"
                      "保留此面板只是为了让子面板的存在不显得突兀",
                      HELPCTX(no_help));
        }

        if (!midsession) {

            s = ctrl_getset(b, "连接/SSH", "data",
                            "传送到服务器的数据");
            ctrl_editbox(s, "远程命令(R)：", 'r', 100,
                         HELPCTX(ssh_command),
                         conf_editbox_handler, I(CONF_remote_cmd), ED_STR);

            s = ctrl_getset(b, "连接/SSH", "protocol", "协议选项");
            ctrl_checkbox(s, "完全不运行 Shell 或命令(N)", 'n',
                          HELPCTX(ssh_noshell),
                          conf_checkbox_handler,
                          I(CONF_ssh_no_shell));
        }

        if (!midsession || !(protcfginfo == 1 || protcfginfo == -1)) {
            s = ctrl_getset(b, "连接/SSH", "protocol", "协议选项");

            ctrl_checkbox(s, "启用压缩(E)", 'e',
                          HELPCTX(ssh_compress),
                          conf_checkbox_handler,
                          I(CONF_compression));
        }

        if (!midsession) {
            s = ctrl_getset(b, "连接/SSH", "sharing", "在 PuTTY 工具之间共享 SSH 连接");

            ctrl_checkbox(s, "共享可用的 SSH 连接", 's',
                          HELPCTX(ssh_share),
                          conf_checkbox_handler,
                          I(CONF_ssh_connection_sharing));

            ctrl_text(s, "共享连接中允许的角色：",
                      HELPCTX(ssh_share));
            ctrl_checkbox(s, "上游（连接真实服务器）(U)", 'u',
                          HELPCTX(ssh_share),
                          conf_checkbox_handler,
                          I(CONF_ssh_connection_sharing_upstream));
            ctrl_checkbox(s, "下游（连接上游 PuTTY）(D)", 'd',
                          HELPCTX(ssh_share),
                          conf_checkbox_handler,
                          I(CONF_ssh_connection_sharing_downstream));
        }

        if (!midsession) {
            s = ctrl_getset(b, "连接/SSH", "protocol", "协议选项");

            ctrl_radiobuttons(s, "首选的 SSH 协议版本：", NO_SHORTCUT, 2,
                              HELPCTX(ssh_protocol),
                              conf_radiobutton_handler,
                              I(CONF_sshprot),
                              "2", '2', I(3),
                              "1 (不安全)", '1', I(0));
        }

        /*
         * The Connection/SSH/Kex panel. (Owing to repeat key
         * exchange, much of this is meaningful in mid-session _if_
         * we're using SSH-2 and are not a connection-sharing
         * downstream, or haven't decided yet.)
         */
        if (protcfginfo != 1 && protcfginfo != -1) {
            ctrl_settitle(b, "连接/SSH/密钥",
                          "SSH 密钥交换设置");

            s = ctrl_getset(b, "连接/SSH/密钥", "main",
                            "密钥交换算法选项");
            c = ctrl_draglist(s, "算法优先级(S)：", 's',
                              HELPCTX(ssh_kexlist),
                              kexlist_handler, P(NULL));
            c->listbox.height = 10;
#ifndef NO_GSSAPI
            ctrl_checkbox(s, "尝试 GSSAPI 密钥交换(K)",
                          'k', HELPCTX(ssh_gssapi),
                          conf_checkbox_handler,
                          I(CONF_try_gssapi_kex));
#endif

            s = ctrl_getset(b, "连接/SSH/密钥", "repeat",
                            "密钥重新交换选项");

            ctrl_editbox(s, "触发重新交换密钥前的最大时长（分钟，0 表示不限制）(T)：", 't', 20,
                         HELPCTX(ssh_kex_repeat),
                         conf_editbox_handler,
                         I(CONF_ssh_rekey_time),
                         ED_INT);
#ifndef NO_GSSAPI
            ctrl_editbox(s, "GSS 检查间隔（分钟，0 表示不检查）", NO_SHORTCUT, 20,
                         HELPCTX(ssh_kex_repeat),
                         conf_editbox_handler,
                         I(CONF_gssapirekey),
                         ED_INT);
#endif
            ctrl_editbox(s, "触发重新交换密钥的最大数据量（0 表示不限制）(X)：", 'x', 20,
                         HELPCTX(ssh_kex_repeat),
                         conf_editbox_handler,
                         I(CONF_ssh_rekey_data),
                         ED_STR);
            ctrl_text(s, "(用 1M 表示 1 兆字节，1G 表示 1 吉字节，依此类推)",
                      HELPCTX(ssh_kex_repeat));
        }

        /*
         * The 'Connection/SSH/Host keys' panel.
         */
        if (protcfginfo != 1 && protcfginfo != -1) {
            ctrl_settitle(b, "连接/SSH/主机密钥",
                          "SSH 主机密钥设置");

            s = ctrl_getset(b, "连接/SSH/主机密钥", "main",
                            "主机密钥算法优先顺序");
            c = ctrl_draglist(s, "算法优先级(S)：", 's',
                              HELPCTX(ssh_hklist),
                              hklist_handler, P(NULL));
            c->listbox.height = 5;

            ctrl_checkbox(s, "已知主机密钥的首选算法(P)",
                          'p', HELPCTX(ssh_hk_known), conf_checkbox_handler,
                          I(CONF_ssh_prefer_known_hostkeys));
        }

        /*
         * Manual host key configuration is irrelevant mid-session,
         * as we enforce that the host key for rekeys is the
         * same as that used at the start of the session.
         */
        if (!midsession) {
            s = ctrl_getset(b, "连接/SSH/主机密钥", "hostkeys",
                            "为本连接手动配置主机密钥");

            ctrl_columns(s, 2, 75, 25);
            c = ctrl_text(s, "可接受的主机密钥或指纹：",
                          HELPCTX(ssh_kex_manual_hostkeys));
            c->column = 0;
            /* You want to select from the list, _then_ hit Remove. So
             * tab order should be that way round. */
            mh = (struct manual_hostkey_data *)
                ctrl_alloc(b,sizeof(struct manual_hostkey_data));
            mh->rembutton = ctrl_pushbutton(s, "删除(R)", 'r',
                                            HELPCTX(ssh_kex_manual_hostkeys),
                                            manual_hostkey_handler, P(mh));
            mh->rembutton->column = 1;
            mh->rembutton->delay_taborder = true;
            mh->listbox = ctrl_listbox(s, NULL, NO_SHORTCUT,
                                       HELPCTX(ssh_kex_manual_hostkeys),
                                       manual_hostkey_handler, P(mh));
            /* This list box can't be very tall, because there's not
             * much room in the pane on Windows at least. This makes
             * it become really unhelpful if a horizontal scrollbar
             * appears, so we suppress that. */
            mh->listbox->listbox.height = 2;
            mh->listbox->listbox.hscroll = false;
            ctrl_tabdelay(s, mh->rembutton);
            mh->keybox = ctrl_editbox(s, "密钥(K)", 'k', 80,
                                      HELPCTX(ssh_kex_manual_hostkeys),
                                      manual_hostkey_handler, P(mh), P(NULL));
            mh->keybox->column = 0;
            mh->addbutton = ctrl_pushbutton(s, "添加密钥(Y)", 'y',
                                            HELPCTX(ssh_kex_manual_hostkeys),
                                            manual_hostkey_handler, P(mh));
            mh->addbutton->column = 1;
            ctrl_columns(s, 1, 100);
        }

        /*
         * But there's no reason not to forbid access to the host CA
         * configuration box, which is common across sessions in any
         * case.
         */
        s = ctrl_getset(b, "连接/SSH/主机密钥", "ca",
                        "配置受信任的证书颁发机构");
        c = ctrl_pushbutton(s, "配置主机 CA", NO_SHORTCUT,
                            HELPCTX(ssh_kex_cert),
                            host_ca_button_handler, I(0));

        if (!midsession || !(protcfginfo == 1 || protcfginfo == -1)) {
            /*
             * The Connection/SSH/Cipher panel.
             */
            ctrl_settitle(b, "连接/SSH/加密",
                          "SSH 加密设置");

            s = ctrl_getset(b, "连接/SSH/加密",
                            "encryption", "加密选项");
            c = ctrl_draglist(s, "加密算法优先级(S)：", 's',
                              HELPCTX(ssh_ciphers),
                              cipherlist_handler, P(NULL));
            c->listbox.height = 6;

            ctrl_checkbox(s, "在 SSH-2 中启用旧版单重 DES(I)", 'i',
                          HELPCTX(ssh_ciphers),
                          conf_checkbox_handler,
                          I(CONF_ssh2_des_cbc));
        }

        if (!midsession) {

            /*
             * The Connection/SSH/Auth panel.
             */
            ctrl_settitle(b, "连接/SSH/认证",
                          "SSH 认证设置");

            s = ctrl_getset(b, "连接/SSH/认证", "main", NULL);
            ctrl_checkbox(s, "显示认证前通告（仅 SSH-2）(D)",
                          'd', HELPCTX(ssh_auth_banner),
                          conf_checkbox_handler,
                          I(CONF_ssh_show_banner));
            ctrl_checkbox(s, "完全跳过认证（仅 SSH-2）(B)", 'b',
                          HELPCTX(ssh_auth_bypass),
                          conf_checkbox_handler,
                          I(CONF_ssh_no_userauth));
            ctrl_checkbox(s, "认证未经实质校验即成功时断开连接(N)",
                          'n', HELPCTX(ssh_no_trivial_userauth),
                          conf_checkbox_handler,
                          I(CONF_ssh_no_trivial_userauth));

            s = ctrl_getset(b, "连接/SSH/认证", "methods",
                            "认证方式");
            ctrl_checkbox(s, "尝试使用 Pageant 认证", 'p',
                          HELPCTX(ssh_auth_pageant),
                          conf_checkbox_handler,
                          I(CONF_tryagent));
            ctrl_checkbox(s, "尝试使用 TIS 或 CryptoCard 认证（SSH-1）(M)", 'm',
                          HELPCTX(ssh_auth_tis),
                          conf_checkbox_handler,
                          I(CONF_try_tis_auth));
            ctrl_checkbox(s, "尝试使用 keyboard-interactive（键盘交互）认证（SSH-2）(I)",
                          'i', HELPCTX(ssh_auth_ki),
                          conf_checkbox_handler,
                          I(CONF_try_ki_auth));

            s = ctrl_getset(b, "连接/SSH/认证", "aux",
                            "其他认证相关选项");
            ctrl_checkbox(s, "允许密钥代理转发(F)", 'f',
                          HELPCTX(ssh_auth_agentfwd),
                          conf_checkbox_handler, I(CONF_agentfwd));
            ctrl_checkbox(s, "允许在 SSH-2 中尝试更改用户名", NO_SHORTCUT,
                          HELPCTX(ssh_auth_changeuser),
                          conf_checkbox_handler,
                          I(CONF_change_username));

            ctrl_settitle(b, "连接/SSH/认证/证书",
                          "用于认证的凭据");

            s = ctrl_getset(b, "连接/SSH/认证/证书", "publickey",
                            "公钥认证");
            /*
             * 顺序：证书框在上，私钥框在下。
             *
             * 只是显示次序的调整，两者的 CONF 绑定、快捷键字母都不动：
             * 私钥仍是 (K)、证书仍是 (E)，导入按钮的 context2 仍指私钥框
             * （转换结果回填到私钥，不是证书）。控件顺序与配置语义无关，
             * 但 keyfilesel 必须在私钥那一次 ctrl_filesel 之后才拿到句柄，
             * 所以私钥这次调用要保留在按钮之前。
             */
            ctrl_filesel(s, "与私钥一起使用的证书（可选）(E)：", 'e',
                         FILTER_ALL_FILES, false, "选择证书文件",
                         HELPCTX(ssh_auth_cert),
                         conf_filesel_handler, I(CONF_detached_cert));
            dlgcontrol *keyfilesel =
                ctrl_filesel(s, "认证私钥文件(K)：", 'k',
                             FILTER_KEY_FILES, false, "选择私钥文件",
                             HELPCTX(ssh_auth_privkey),
                             cn_keyfile_handler, I(CONF_keyfile));
            dlgcontrol *importbutton =
                ctrl_pushbutton(s, "导入并转换密钥(I)...", 'i',
                                HELPCTX(no_help),
                                keyimport_button_handler, I(0));
            /* 按钮回调据此把转换结果回填到上面的私钥框 */
            importbutton->context2 = P(keyfilesel);

            /*
             * 导入按钮下方的格式说明。
             *
             * 每行一个 ctrl_text，各自独立成段，不靠 \n 拼接。
             * staticwrap() 现在是在宽字符空间测量与断行的（见
             * windows/controls.c），中文折行本身已经可靠；分成两个
             * 控件仍然更合适：这两句说的是两件事（支持哪些格式 /
             * 转换后做什么），分成两段在视觉上就是两组信息。
             *
             * 两句长度都控制在卡片可用宽度内（120 DPI 下约 266 px），
             * 一行放得下，不再出现「第二行只剩几个字」的断行。
             * 改文案时请复测：超宽会被折行，且第二行会明显短于第一行。
             *
             * 内容必须与 keyimport.c 的 importable_formats 一致：
             * 转换器实际只吃 OpenSSH 新旧两种和 ssh.com 三种。
             */
            ctrl_text(s, "支持 OpenSSH 新旧格式与 ssh.com 私钥。",
                      HELPCTX(no_help));
            ctrl_text(s, "转换后同目录生成 .ppk 并填入上方私钥框。",
                      HELPCTX(no_help));

            s = ctrl_getset(b, "连接/SSH/认证/证书", "plugin",
                            "提供认证响应的插件");
            ctrl_editbox(s, "要运行的插件命令：", NO_SHORTCUT, 100,
                         HELPCTX(ssh_auth_plugin),
                         conf_editbox_handler, I(CONF_auth_plugin), ED_STR);
#ifndef NO_GSSAPI
            /*
             * Connection/SSH/Auth/GSSAPI, which sadly won't fit on
             * the main Auth panel.
             */
            ctrl_settitle(b, "连接/SSH/认证/GSSAPI",
                          "GSSAPI 认证设置");
            s = ctrl_getset(b, "连接/SSH/认证/GSSAPI", "gssapi", NULL);

            ctrl_checkbox(s, "尝试使用 GSSAPI 认证（仅 SSH-2）(T)",
                          't', HELPCTX(ssh_gssapi),
                          conf_checkbox_handler,
                          I(CONF_try_gssapi_auth));

            ctrl_checkbox(s, "尝试使用 GSSAPI 密钥交换（仅 SSH-2）(K)",
                          'k', HELPCTX(ssh_gssapi),
                          conf_checkbox_handler,
                          I(CONF_try_gssapi_kex));

            ctrl_checkbox(s, "允许 GSSAPI 凭据委托(L)", 'l',
                          HELPCTX(ssh_gssapi_delegation),
                          conf_checkbox_handler,
                          I(CONF_gssapifwd));

            /*
             * GSSAPI library selection.
             */
            if (ngsslibs > 1) {
                c = ctrl_draglist(s, "GSSAPI 库优先级：",
                                  'p', HELPCTX(ssh_gssapi_libraries),
                                  gsslist_handler, P(NULL));
                c->listbox.height = ngsslibs;

                /*
                 * I currently assume that if more than one GSS
                 * library option is available, then one of them is
                 * 'user-supplied' and so we should present the
                 * following file selector. This is at least half-
                 * reasonable, because if we're using statically
                 * linked GSSAPI then there will only be one option
                 * and no way to load from a user-supplied library,
                 * whereas if we're using dynamic libraries then
                 * there will almost certainly be some default
                 * option in addition to a user-supplied path. If
                 * anyone ever ports PuTTY to a system on which
                 * dynamic-library GSSAPI is available but there is
                 * absolutely no consensus on where to keep the
                 * libraries, there'll need to be a flag alongside
                 * ngsslibs to control whether the file selector is
                 * displayed.
                 */

                ctrl_filesel(s, "用户支持的 GSSAPI 库路径：", 's',
                             FILTER_DYNLIB_FILES, false, "选择库文件",
                             HELPCTX(ssh_gssapi_libraries),
                             conf_filesel_handler,
                             I(CONF_ssh_gss_custom));
            }
#endif
        }

        if (!midsession) {
            /*
             * The Connection/SSH/TTY panel.
             */
            ctrl_settitle(b, "连接/SSH/TTY", "远程终端设置");

            s = ctrl_getset(b, "连接/SSH/TTY", "sshtty", NULL);
            ctrl_checkbox(s, "不分配伪终端(P)", 'p',
                          HELPCTX(ssh_nopty),
                          conf_checkbox_handler,
                          I(CONF_nopty));

            s = ctrl_getset(b, "连接/SSH/TTY", "ttymodes",
                            "终端模式");
            td = (struct ttymodes_data *)
                ctrl_alloc(b, sizeof(struct ttymodes_data));
            ctrl_text(s, "要发送的终端模式：", HELPCTX(ssh_ttymodes));
            td->listbox = ctrl_listbox(s, NULL, NO_SHORTCUT,
                                       HELPCTX(ssh_ttymodes),
                                       ttymodes_handler, P(td));
            td->listbox->listbox.height = 8;
            td->listbox->listbox.ncols = 2;
            td->listbox->listbox.percentages = snewn(2, int);
            td->listbox->listbox.percentages[0] = 40;
            td->listbox->listbox.percentages[1] = 60;
            ctrl_columns(s, 2, 75, 25);
            c = ctrl_text(s, "为所选模式发送：", HELPCTX(ssh_ttymodes));
            c->column = 0;
            td->setbutton = ctrl_pushbutton(s, "设置(S)", 's',
                                            HELPCTX(ssh_ttymodes),
                                            ttymodes_handler, P(td));
            td->setbutton->column = 1;
            td->setbutton->delay_taborder = true;
            ctrl_columns(s, 1, 100);        /* column break */
            /* Bit of a hack to get the value radio buttons and
             * edit-box on the same row. */
            ctrl_columns(s, 2, 75, 25);
            td->valradio = ctrl_radiobuttons(s, NULL, NO_SHORTCUT, 3,
                                             HELPCTX(ssh_ttymodes),
                                             ttymodes_handler, P(td),
                                             "自动", NO_SHORTCUT, P(NULL),
                                             "无", NO_SHORTCUT, P(NULL),
                                             "指定：", NO_SHORTCUT, P(NULL));
            td->valradio->column = 0;
            td->valbox = ctrl_editbox(s, NULL, NO_SHORTCUT, 100,
                                      HELPCTX(ssh_ttymodes),
                                      ttymodes_handler, P(td), P(NULL));
            td->valbox->column = 1;
            td->valbox->align_next_to = td->valradio;
            ctrl_tabdelay(s, td->setbutton);
        }

        if (!midsession) {
            /*
             * The Connection/SSH/X11 panel.
             */
            ctrl_settitle(b, "连接/SSH/X11",
                          "SSH X11 转发设置");

            s = ctrl_getset(b, "连接/SSH/X11", "x11", "X11 转发");
            ctrl_checkbox(s, "启用 X11 转发(E)", 'e',
                          HELPCTX(ssh_tunnels_x11),
                          conf_checkbox_handler,I(CONF_x11_forward));
            ctrl_editbox(s, "X 显示位置（DISPLAY）：", 'x', 50,
                         HELPCTX(ssh_tunnels_x11),
                         conf_editbox_handler, I(CONF_x11_display), ED_STR);
            ctrl_radiobuttons(s, "远程 X11 认证协议(U)", 'u', 2,
                              HELPCTX(ssh_tunnels_x11auth),
                              conf_radiobutton_handler,
                              I(CONF_x11_auth),
                              "MIT-Magic-Cookie-1", I(X11_MIT),
                              "XDM-Authorization-1", I(X11_XDM));
        }

        /*
         * The Tunnels panel _is_ still available in mid-session.
         */
        ctrl_settitle(b, "连接/SSH/隧道",
                      "SSH 端口转发设置");

        s = ctrl_getset(b, "连接/SSH/隧道", "portfwd",
                        "端口转发");
        ctrl_checkbox(s, "本地端口接受其他主机的连接(T)",'t',
                      HELPCTX(ssh_tunnels_portfwd_localhost),
                      conf_checkbox_handler,
                      I(CONF_lport_acceptall));
        ctrl_checkbox(s, "远程端口同样接受连接（仅 SSH-2）(P)", 'p',
                      HELPCTX(ssh_tunnels_portfwd_localhost),
                      conf_checkbox_handler,
                      I(CONF_rport_acceptall));

        ctrl_columns(s, 3, 55, 20, 25);
        c = ctrl_text(s, "转发端口：", HELPCTX(ssh_tunnels_portfwd));
        c->column = COLUMN_FIELD(0,2);
        /* You want to select from the list, _then_ hit Remove. So tab order
         * should be that way round. */
        pfd = (struct portfwd_data *)ctrl_alloc(b,sizeof(struct portfwd_data));
        pfd->rembutton = ctrl_pushbutton(s, "删除(R)", 'r',
                                         HELPCTX(ssh_tunnels_portfwd),
                                         portfwd_handler, P(pfd));
        pfd->rembutton->column = 2;
        pfd->rembutton->delay_taborder = true;
        pfd->listbox = ctrl_listbox(s, NULL, NO_SHORTCUT,
                                    HELPCTX(ssh_tunnels_portfwd),
                                    portfwd_handler, P(pfd));
        pfd->listbox->listbox.height = 3;
        pfd->listbox->listbox.ncols = 2;
        pfd->listbox->listbox.percentages = snewn(2, int);
        pfd->listbox->listbox.percentages[0] = 20;
        pfd->listbox->listbox.percentages[1] = 80;
        ctrl_tabdelay(s, pfd->rembutton);
        ctrl_text(s, "添加新的转发端口：", HELPCTX(ssh_tunnels_portfwd));
        /* You want to enter source, destination and type, _then_ hit Add.
         * Again, we adjust the tab order to reflect this. */
        pfd->addbutton = ctrl_pushbutton(s, "添加(D)", 'd',
                                         HELPCTX(ssh_tunnels_portfwd),
                                         portfwd_handler, P(pfd));
        pfd->addbutton->column = 2;
        pfd->addbutton->delay_taborder = true;
        pfd->sourcebox = ctrl_editbox(s, "源端口(S)：", 's', 40,
                                      HELPCTX(ssh_tunnels_portfwd),
                                      portfwd_handler, P(pfd), P(NULL));
        pfd->sourcebox->column = 0;
        pfd->destbox = ctrl_editbox(s, "目标地址(I)", 'i', 67,
                                    HELPCTX(ssh_tunnels_portfwd),
                                    portfwd_handler, P(pfd), P(NULL));
        pfd->direction = ctrl_radiobuttons(s, NULL, NO_SHORTCUT, 3,
                                           HELPCTX(ssh_tunnels_portfwd),
                                           portfwd_handler, P(pfd),
                                           "本地(L)", 'l', P(NULL),
                                           "远程(M)", 'm', P(NULL),
                                           "动态(Y)", 'y', P(NULL));
#ifndef NO_IPV6
        pfd->addressfamily =
            ctrl_radiobuttons(s, NULL, NO_SHORTCUT, 3,
                              HELPCTX(ssh_tunnels_portfwd_ipversion),
                              portfwd_handler, P(pfd),
                              "自动(U)", 'u', I(ADDRTYPE_UNSPEC),
                              "IPv4", '4', I(ADDRTYPE_IPV4),
                              "IPv6", '6', I(ADDRTYPE_IPV6));
#endif
        ctrl_tabdelay(s, pfd->addbutton);
        ctrl_columns(s, 1, 100);

        if (!midsession) {
            /*
             * The Connection/SSH/Bugs panels.
             */
            ctrl_settitle(b, "连接/SSH/错误兼容",
                          "SSH 服务器缺陷兼容设置");

            s = ctrl_getset(b, "连接/SSH/错误兼容", "main",
                            "检测 SSH 服务端中的已知缺陷");
            ctrl_droplist(s, "无法处理 SSH-2 ignore 消息", '2', 20,
                          HELPCTX(ssh_bugs_ignore2),
                          sshbug_handler, I(CONF_sshbug_ignore2));
            ctrl_droplist(s, "无法正确处理 SSH-2 密钥重新交换(K)", 'k', 20,
                          HELPCTX(ssh_bugs_rekey2),
                          sshbug_handler, I(CONF_sshbug_rekey2));
            ctrl_droplist(s, "无法处理 PuTTY 的 SSH-2 'winadj' 请求", 'j',
                          20, HELPCTX(ssh_bugs_winadj),
                          sshbug_handler, I(CONF_sshbug_winadj));
            ctrl_droplist(s, "仍回复已关闭通道上的请求(Q)", 'q', 20,
                          HELPCTX(ssh_bugs_chanreq),
                          sshbug_handler, I(CONF_sshbug_chanreq));
            ctrl_droplist(s, "忽略 SSH-2 最大数据包长度(X)", 'x', 20,
                          HELPCTX(ssh_bugs_maxpkt2),
                          sshbug_handler, I(CONF_sshbug_maxpkt2));

            s = ctrl_getset(b, "连接/SSH/错误兼容", "manual",
                            "手动启用的兼容性处理");
            ctrl_droplist(s, "丢弃在问候语之前发送的数据(D)", 'd', 20,
                          HELPCTX(ssh_bugs_dropstart),
                          sshbug_handler_manual_only,
                          I(CONF_sshbug_dropstart));
            ctrl_droplist(s, "无法处理 PuTTY 的完整 KEXINIT", 'p', 20,
                          HELPCTX(ssh_bugs_filter_kexinit),
                          sshbug_handler_manual_only,
                          I(CONF_sshbug_filter_kexinit));

            ctrl_settitle(b, "连接/SSH/更多错误兼容",
                          "更多 SSH 服务器缺陷兼容设置");

            s = ctrl_getset(b, "连接/SSH/更多错误兼容", "main",
                            "检测 SSH 服务端中的已知缺陷");
            ctrl_droplist(s, "旧的 RSA/SHA2 证书算法命名(L)", 'l', 20,
                          HELPCTX(ssh_bugs_rsa_sha2_cert_userauth),
                          sshbug_handler,
                          I(CONF_sshbug_rsa_sha2_cert_userauth));
            ctrl_droplist(s, "需要对 SSH-2 RSA 签名进行填充(P)", 'p', 20,
                          HELPCTX(ssh_bugs_rsapad2),
                          sshbug_handler, I(CONF_sshbug_rsapad2));
            ctrl_droplist(s, "只支持 pre-RFC4419 SSH-2 DH GEX", 'd', 20,
                          HELPCTX(ssh_bugs_oldgex2),
                          sshbug_handler, I(CONF_sshbug_oldgex2));
            ctrl_droplist(s, "SSH-2 HMAC 密钥计算有误(M)", 'm', 20,
                          HELPCTX(ssh_bugs_hmac2),
                          sshbug_handler, I(CONF_sshbug_hmac2));
            ctrl_droplist(s, "SSH-2 公钥认证中误用会话 ID(N)", 'n', 20,
                          HELPCTX(ssh_bugs_pksessid2),
                          sshbug_handler, I(CONF_sshbug_pksessid2));
            ctrl_droplist(s, "SSH-2 加密密钥计算有误(E)", 'e', 20,
                          HELPCTX(ssh_bugs_derivekey2),
                          sshbug_handler, I(CONF_sshbug_derivekey2));
            ctrl_droplist(s, "无法处理 SSH-1 ignore 消息(I)", 'i', 20,
                          HELPCTX(ssh_bugs_ignore1),
                          sshbug_handler, I(CONF_sshbug_ignore1));
            ctrl_droplist(s, "拒绝所有 SSH-1 明文密码认证(S)", 's', 20,
                          HELPCTX(ssh_bugs_plainpw1),
                          sshbug_handler, I(CONF_sshbug_plainpw1));
            ctrl_droplist(s, "无法处理 SSH-1 RSA 认证", 'r', 20,
                          HELPCTX(ssh_bugs_rsa1),
                          sshbug_handler, I(CONF_sshbug_rsa1));
        }
    }

    /*
     * cn: 串口参数现集中在会话页（2026-12-07 主人要求）。
     *
     * 连接类型选「串口」时，会话页下方「已保存的会话」整块变成
     * 「串口配置」：波特率、数据位、停止位、校验位、流控制逐行列出，
     * 单击一行弹出可选值菜单，选中即写进 Conf（这就是实际连接参数），
     * 并随「保存」持久化到默认设置。顶部仍保留「串口(N) / 波特率(P)」
     * 两个主输入框。
     *
     * 原「连接/串口」独立页面的厂商预设表（serial_standards / serial_ui
     * 等）没有恢复：那几个条目除老式 7-E-1 外都是 8-N-1，只有波特率
     * 不同，而波特率在列表里已能任选。
     */

    if (DISPLAY_RECONFIGURABLE_PROTOCOL(PROT_TELNET)) {
        /*
         * The Connection/Telnet panel.
         */
        ctrl_settitle(b, "连接/Telnet",
                      "Telnet 连接设置");

        s = ctrl_getset(b, "连接/Telnet", "protocol",
                        "Telnet 协议调整");

        if (!midsession) {
            ctrl_radiobuttons(s, "OLD_ENVIRON 歧义处理：",
                              NO_SHORTCUT, 2,
                              HELPCTX(telnet_oldenviron),
                              conf_radiobutton_bool_handler,
                              I(CONF_rfc_environ),
                              "BSD (常用)", 'b', I(false),
                              "RFC 1408 (不常用)", 'f', I(true));
            ctrl_radiobuttons(s, "Telnet 协商模式：", 't', 2,
                              HELPCTX(telnet_passive),
                              conf_radiobutton_bool_handler,
                              I(CONF_passive_telnet),
                              "被动", I(true), "主动", I(false));
        }
        ctrl_checkbox(s, "键盘发送 Telnet 特殊命令(K)", 'k',
                      HELPCTX(telnet_specialkeys),
                      conf_checkbox_handler,
                      I(CONF_telnet_keyboard));
        ctrl_checkbox(s, "回车键发送 Telnet 新行命令而非 ^M",
                      'm', HELPCTX(telnet_newline),
                      conf_checkbox_handler,
                      I(CONF_telnet_newline));
    }
}
