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
#include <stdbool.h>

/* 眼睛被点击时回调，ctx 原样回传。 */
typedef void (*cn_passbox_eye_fn)(void *ctx);

/* 清除（叉）被点击时回调：edit 是图标所挂的输入框，ctx 原样回传。 */
typedef void (*cn_clear_fn)(HWND edit, void *ctx);

/*
 * 通用清除按钮：把一颗叉图标挂到 icon_parent 上（任意 Edit，或 combobox
 * 顶层窗口），点击时调 on_clear(ctx)。text_edit 是真正存文本的控件，
 * 用来设 EM_SETMARGINS 让出右边距；两者相同（纯 Edit）时传同一个句柄。
 *
 * combobox 场景：icon_parent 传 combo 顶层，text_edit 传它的内部 Edit。
 * 图标因此能贴到 combo 最右侧的箭头区（网络模式下那段是空白），而不是
 * 憋在内部 Edit 的右缘留一大截空。
 */
void cn_clear_button_sync(HWND icon_parent, HWND text_edit, bool with_eye,
                          cn_clear_fn on_clear, cn_passbox_eye_fn eyetoggle,
                          void *ctx);
void cn_edit_clear_remove(HWND icon_parent);

/*
 * 给 passbox 装上两个图标；已装过就只重新定位（切页回来控件是新的，
 * 属性自然也是新的，所以不会重复创建）。
 *
 * 图标直接挂在 passbox 下，不需要对话框句柄。每次
 * refresh_session_buttons 都调一次，代价只有两次 MoveWindow。
 */
void cn_passbox_icons_sync(HWND passbox,
                           cn_passbox_eye_fn eyetoggle, void *ctx);

/* 解除关联并销毁图标（Edit 销毁时子窗口会连带销毁，此处用于显式清理）。 */
void cn_edit_clear_remove(HWND edit);

#endif /* PUTTY_CN_PASSBOX_ICONS_H */
