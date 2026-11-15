/*
 * cn: 密码框内置图标按钮。
 *
 * 在「凭据（密码）」输入框内部右侧画两个小图标 —— 清除（叉）和明文
 * 切换（眼睛）。替代早先排在输入框外面的「显」按钮：按钮占一整列，
 * 密码框被挤窄，两个功能也离得太远。
 *
 * 图标是 Edit 的子窗口，位置随 Edit 自动跟随，文字区靠 EM_SETMARGINS
 * 留出右边距，不会压到图标底下。
 */

#ifndef PUTTY_CN_PASSBOX_ICONS_H
#define PUTTY_CN_PASSBOX_ICONS_H

#include <windows.h>

/* 眼睛被点击时回调，ctx 原样回传。 */
typedef void (*cn_passbox_eye_fn)(void *ctx);

/*
 * 给 passbox 装上两个图标；已装过就只重新定位（切页回来控件是新的，
 * 属性自然也是新的，所以不会重复创建）。
 *
 * 图标直接挂在 passbox 下，不需要对话框句柄。每次
 * refresh_session_buttons 都调一次，代价只有两次 MoveWindow。
 */
void cn_passbox_icons_sync(HWND passbox,
                           cn_passbox_eye_fn eyetoggle, void *ctx);

/* 解除关联并销毁图标（passbox 销毁时子窗口会连带销毁，此处用于显式清理）。 */
void cn_passbox_icons_clear(HWND passbox);

#endif /* PUTTY_CN_PASSBOX_ICONS_H */
