# AGENTS.md — putty-cn 项目级规矩

> 本文件只对该工作区生效。语言、汇报风格、人格等会话级规矩见全局
> `~/.zcode/AGENTS.md`，此处不重复。

---

## 一、构建与验证

### 1.1 每次编译必递增版本号

改 `src/version.h` 三处，同步递增（当前 `cn9.0.NNN`）：

- `TEXTVER "cn9.0.NNN"`
- `SSHVER "-CN9.0.NNN"`
- `BINARY_VERSION 9,0,NNN,0`

编译必须带 `-CleanRc`。**版本号只能用 Edit 精确改**，禁止用 PowerShell
`Set-Content` / `-replace` 批量替换 —— 曾把中文注释写成 GBK 乱码，还把
`-CN` 误改成 `-cn`。

### 1.2 版本号更新必须配一次本地 git commit

只要动了 `version.h`，就立刻做一次本地提交作为回退锚点，不许让版本号
递增裸奔在工作区。**仅限本地 commit**，推送仍要先问。

### 1.3 ⭐ 构建通过后的验收规矩（2026-12-04 主人定）

**构建通过后，直接打开 putty 程序，结束任务，由主人亲自实测验证。**

- 构建成功后**不要**自己写探针程序、截图、跑自动化 UI 验证去「替主人
  验收」。
- 正确做法：编译通过 → 启动 `dist\putty.exe` → 告诉主人「构建已通过，
  可以实测」并说明该测哪几项 → 结束本轮，等主人反馈。
- 理由：GUI 观感、位置是否对、手感顺不顺，只有主人点得准。自造探针
  反复来回，既慢又常常验错方向（2026-12 多次：探针证明「存在」而主人
  看得见的是「位置不对」）。

例外：纯逻辑、无界面、可完全自动化的断言（如某函数返回值、日志内容），
仍可自行验证；但**任何涉及界面观感的，一律交给主人**。

### 1.4 编译前先清掉占用进程

`ld.exe: cannot open output file putty.exe: Permission denied` 是运行中的
putty 锁住了产物。先结束 `putty.exe` 进程再编译（测试直接用正式版，
被占用就结束进程，主人已授权）。

### 1.5 构建脚本调用方式

```bash
cd /c/Users/Wrok/Repos/putty-cn
env -u TMP -u TEMP ~/bin/pwsh-safe - <<'EOF'
& "C:\Users\Wrok\Repos\putty-cn\build.ps1" -CleanRc
EOF
```

必须带 `env -u TMP -u TEMP`：否则脚本内部覆盖的 TMP 会让 gcc 报
`Cannot create temporary file in ...`。

### 1.6 运行 Python 用真实路径

本机 `python` / `py -3` 指向 WindowsApps 占位符时会静默返回 exit 49。
真 Python 在：

```
C:\Users\Wrok\AppData\Local\Programs\Python\Python313\python.exe
```

调用时带 `-X utf8 -I`。

---

## 二、报告与产物

- 报告一律落 `reports/*.md`（已被 `.gitignore` 忽略，不入库）。
- 严禁再建 `.workbuddy/`。
- 抓包、`.pcap` / `.pcapng` 一律不入库（含真实主机 IP）。

## 三、公开仓库脱敏

真实主机 IP、端口、用户名、密钥名、指纹、「无口令」等**一律不得入库**。
报告里的目标信息用 `{用户}` 之类占位符。
