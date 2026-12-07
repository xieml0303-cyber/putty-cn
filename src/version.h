/*
 * cn: 版本号规则（2026-11-17 主人定）：每次编译同步版本号时必须递增，
 * 本轮起从 cn9.0.001 开始，不再带 0.85 前缀。
 *
 * 注意 TEXTVER / SSHVER 里的连字符：SSH 版本串按 RFC 4253 不允许出现
 * 空格以外的空白，但连字符是合法的，沿用原版 -Release- 的写法。
 *
 * BINARY_VERSION 供 Windows 版本资源使用（src/windows/version.rc2 的
 * FILEVERSION / PRODUCTVERSION），**只接受四个 16 位整数**。cn9.0.001
 * 的三段式尾号无法映射成四段，故取 (9, 0, 1, 0)——把 001 读作
 * 「主.次.修订」，修订位取 1；精确的「cn9.0.001」由 TEXTVER 承担，
 * 界面标题与事件日志看到的都是它。
 */
#define TEXTVER "cn9.0.106"
#define SSHVER "-CN9.0.106"
#define BINARY_VERSION 9,0,106,0
