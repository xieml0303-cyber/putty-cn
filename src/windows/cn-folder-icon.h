/*
 * cn-folder-icon.h - 会话列表目录行行首的星标文件夹图标。
 *
 * 像素数据见 cn-folder-icon.c（由 Downloads/24gf-folderStar.png 生成）。
 * 消费方：controls.c 的 listbox owner-draw（hostportcols 分支）。
 */

#ifndef CN_FOLDER_ICON_H
#define CN_FOLDER_ICON_H

#include <windows.h>
#include <stdbool.h>

/*
 * 在 (x, y) 处按原生尺寸（13x13）画图标，源 alpha 混合。
 * 返回 false 表示绘制失败（DIB/AlphaBlend 不可用），调用方应退回
 * 不画图标的纯文字布局。
 */
bool cn_folder_icon_draw(HDC hdc, int x, int y);

int cn_folder_icon_width(void);
int cn_folder_icon_height(void);

#endif /* CN_FOLDER_ICON_H */
