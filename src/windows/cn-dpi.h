/*
 * cn-dpi.h: 逻辑像素 -> 物理像素的唯一折算口径。
 *
 * 本进程没有 DPI 感知声明，跑在系统 DPI 虚拟化下，进程内的 DPI 恒定，
 * 所以取一次缓存即可。原先 sftpwin.c / cn-loading.c / cn-toast.c 各留
 * 一份同构实现，三处窗口的缩放口径容易慢慢长歪；统一到这里。
 *
 * 只依赖 Win32，头文件形式（static）便于各编译单元直接内联。
 */

#ifndef PUTTY_CN_DPI_H
#define PUTTY_CN_DPI_H

#include <windows.h>

static int cn_dpi(int logical)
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

#endif /* PUTTY_CN_DPI_H */
