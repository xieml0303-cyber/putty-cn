/*
 * cn-loading.h: 「正在连接」小转圈 + 结果勾/叉的公共模块。
 *
 * 原先这套动画只活在 sftpwin.c 里，挂在「文件传输」按钮/菜单项旁边，
 * 连上之后定格成绿勾、停一拍再开传输窗口。现在「连接」按钮也要同一套
 * 反馈（先转圈、连上了才弹终端窗口），于是抽成独立模块，两个入口共用
 * 一份实现 —— 样式、节奏、显隐规则都只有一处。
 *
 * 用法（典型是一段同步等待，全程用消息泵推帧）：
 *
 *     CnLoading ld;
 *     cn_loading_create(&ld, owner_hwnd, anchor_rect, false);
 *     ... 干活，期间反复调 cn_loading_pump(&ld, 30) ...
 *     cn_loading_set_done(&ld, true);       // 绿勾
 *     cn_loading_pump_ms(&ld, 300);         // 让用户看清
 *     cn_loading_destroy(&ld);
 *
 * 也可以直接传 anchor_hwnd（比如「连接」按钮），模块自己量它的屏幕矩形。
 */

#ifndef PUTTY_CN_LOADING_H
#define PUTTY_CN_LOADING_H

#include <windows.h>
#include <stdbool.h>

/* 结果状态。NONE 表示还在转圈。 */
#define CN_LOADING_DONE_NONE  0
#define CN_LOADING_DONE_OK    1   /* 绿勾 */
#define CN_LOADING_DONE_FAIL  2   /* 红叉 */

typedef struct CnLoading {
    HWND spin;              /* 小转圈窗口，NULL 表示无锚点/未创建 */
    int frame;              /* 当前动画帧，递增即旋转 */
    int done;               /* CN_LOADING_DONE_* */
} CnLoading;

/*
 * 在锚点旁创建小转圈并开始转。
 *
 * owner     转圈归谁所有：决定最小化隐藏、切走隐藏，也决定 z-order 圈子。
 *           传配置框就是配置框。
 * anchor    锚点屏幕矩形（通常是按钮）。转圈贴在它左侧框外。
 *           传 NULL 且 anchor_hwnd 非空时，模块自己 GetWindowRect 量。
 * anchor_hwnd  锚点窗口句柄，anchor 为 NULL 时用它取矩形。
 *
 * 找不到锚点（两个都为空、或锚点不可见）就不建窗口，spin 保持 NULL，
 * 后续调用全部安全空转。
 */
void cn_loading_create(CnLoading *ld, HWND owner,
                       const RECT *anchor, HWND anchor_hwnd);

/*
 * 用锚点位置规则变体：贴在锚点**右侧**（菜单项用），其它同上。
 * 菜单栏项左邻是别的菜单项，贴左边会盖字，所以菜单路径要贴右。
 */
void cn_loading_create_side(CnLoading *ld, HWND owner,
                            const RECT *anchor, HWND anchor_hwnd,
                            bool place_right);

/* 定格为结果：成功绿勾 / 失败红叉。调用后停止转圈。 */
void cn_loading_set_done(CnLoading *ld, bool ok);

/* 停下动画并销毁小转圈窗口。幂等，可重复调。 */
void cn_loading_destroy(CnLoading *ld);

/*
 * 泵消息一段时间（毫秒），期间小转圈照常转、显隐照常校正。
 *
 * 用于同步等待：连接、握手这类阻塞操作之间调它，界面才不冻住、动画才
 * 转得动。返回前会把待处理的 Windows 消息都派发掉。
 */
void cn_loading_pump_ms(CnLoading *ld, int msec);

/* 单次泵：最多等 msec 毫秒或直到有消息，推一帧。返回是否有消息处理。 */
bool cn_loading_pump(CnLoading *ld, int msec);

#endif /* PUTTY_CN_LOADING_H */
