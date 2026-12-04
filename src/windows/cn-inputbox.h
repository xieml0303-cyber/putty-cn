/*
 * cn-inputbox.h: 单行文字输入弹窗。
 *
 * 系统没有现成的「输入一行文字」对话框，TaskDialog 又要 Vista 以上且
 * 用法啰嗦，这里自己搭一个小模态窗口：一个标签、一个编辑框、确定取消。
 *
 * 从 sftpwin.c 抽出来：新建目录、重命名两处调用，代码与文件传输窗口
 * 本身没有耦合，独立成文件便于复用与阅读。
 */

#ifndef PUTTY_CN_INPUTBOX_H
#define PUTTY_CN_INPUTBOX_H

#include <windows.h>
#include <stdbool.h>

/*
 * 弹输入框，接受则把文字写回 buf 并返回 true。
 *
 * parent 传父窗口（弹窗居中于它，模态期间禁用它）；title / prompt 是
 * UTF-8 文案；buf / cap 是接收缓冲（宽字符，调用方提供）。
 */
bool cn_input_box(HWND parent, const char *title, const char *prompt,
                  wchar_t *buf, int cap);

#endif /* PUTTY_CN_INPUTBOX_H */
