/*
 * windows/utils/defaults.c: default settings that are specific to Windows.
 */

#include "putty.h"

#include <commctrl.h>

FontSpec *platform_default_fontspec(const char *name)
{
    /*
     * cn: 默认字体取「默认设置」会话在用的 DejaVu Sans Mono 12。
     * 这是本机常用等宽字体；没装该字体的机器会由 Windows 字体映射
     * 自动替换。
     */
    if (!strcmp(name, "Font"))
        return fontspec_new("DejaVu Sans Mono", false, 12, 0);
    else
        return fontspec_new_default();
}

Filename *platform_default_filename(const char *name)
{
    if (!strcmp(name, "LogFileName"))
        return filename_from_str("putty.log");
    else
        return filename_from_str("");
}

char *platform_default_s(const char *name)
{
    /*
     * cn: SerialLine 不设平台默认值，保持空串。配置框发现空串时会
     * 自动选中本机第一个真实串口，即「自动匹配」。
     */
    (void)name;
    return NULL;
}

bool platform_default_b(const char *name, bool def)
{
    return def;
}

int platform_default_i(const char *name, int def)
{
    return def;
}
