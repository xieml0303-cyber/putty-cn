/*
 * cn: 版本号规则（2026-11-17 主人定）：每次编译同步版本号时必须递增，
 * 本轮起从 CN9.0.001 开始。
 *
 * 注意 TEXTVER / SSHVER 里的连字符：SSH 版本串按 RFC 4253 不允许出现
 * 空格以外的空白，但连字符是合法的，原版用 -Release-0-85-CN8.1 的写法，
 * 这里沿用同一形态。
 *
 * BINARY_VERSION 供 Windows 版本资源使用（src/windows/version.rc2 的
 * FILEVERSION / PRODUCTVERSION），**只接受四个 16 位整数**。CN9.0.001
 * 的三段式尾号无法映射成四段，故取功能面 (0, 85, 9, 0)；精确的
 * 「9.0.001」写在 TEXTVER 里，界面与事件日志看到的都是它。
 */
#define TEXTVER "发布版 0.85-cn9.0.001"
#define SSHVER "-Release-0-85-CN9.0.001"
#define BINARY_VERSION 0,85,9,0
