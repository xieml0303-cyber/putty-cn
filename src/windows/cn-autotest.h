/*
 * cn: 配置框脚本化 smoke 测试入口（方案 A）。
 *
 * 用法：
 *   putty -cn-autotest <脚本文件>
 *
 * 程序打开配置框，在对话框就绪后按脚本逐条操作控件并断言，
 * 结果写到「<脚本文件>.result.txt」，随后自动关闭配置框退出。
 * 脚本每行一条命令，# 开头为注释，具体命令见 cn-autotest.c 顶部。
 */

#ifndef PUTTY_CN_AUTOTEST_H
#define PUTTY_CN_AUTOTEST_H

#include "putty.h"
#include <windows.h>
#include <stdbool.h>

/*
 * 执行一轮配置框脚本测试。返回 true 表示脚本全部通过（无 FAIL）。
 * 内部会自行调用 do_config() 并写报告文件。
 */
bool cn_autotest_run(Conf *conf, const char *script_path);

/* 是否处于脚本测试模式（对话框钩子据此决定是否挂定时器）。 */
bool cn_autotest_active(void);

/* 配置框 WM_INITDIALOG 末尾调用；未激活时直接返回。 */
void cn_autotest_dialog_ready(HWND hwnd);

/*
 * 配置框 WM_TIMER 里转发。命中本模块的定时器则执行脚本、结束对话框
 * 并返回 true；否则返回 false，交回原有的 WM_TIMER 处理。
 */
bool cn_autotest_handle_timer(HWND hwnd, UINT_PTR id);

#endif /* PUTTY_CN_AUTOTEST_H */
