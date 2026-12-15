# Codex Quota

一个面向 Windows 的 [TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor) 原生插件，用于在任务栏实时监控 **Codex** 和 **Antigravity (agy)** 的 5 小时 / 周额度及重置倒计时。

![任务栏显示效果](assets/preview.png)

> 红框内为本插件在任务栏中的两行块效果：左侧两组为 Codex（5h / week），右侧两组为 Antigravity（蓝色窗口标签区分）。

## 功能特点

- **双平台监控**：同时支持 OpenAI Codex 与 Google Antigravity（Gemini、Claude/GPT 两组额度），支持保存多个 agy 账号并手动一键切换。
- **灵活展示**：支持单行百分比、纯倒计时、两行紧凑块，以及鼠标悬浮汇总详情。
- **高占用提醒**：按实际已用比例自动变色（>80% 黄色告警、>90% 红色告警）。
- **轻量安全**：原生 C++ 编写，无需额外运行库；直接通过官方本地 CLI 读取额度，不保存也不上传账号凭据。

## 安装

### 前置条件

- **Codex**：已安装原生 `codex.exe` 并使用 ChatGPT 账号完成登录（插件会自动查找，也可在设置里手动指定路径）。
- **Antigravity（可选）**：如需同时查看 agy 额度，需先安装官方 Antigravity CLI，并在终端运行 `agy` 完成登录。

### 安装步骤

1. 从 Releases 下载压缩包并解压。
2. 退出 TrafficMonitor，按所用 TrafficMonitor 的位数，将 `bin/x86/CodexQuota.dll` 或 `bin/x64/CodexQuota.dll` 复制到 TrafficMonitor 的 `plugins` 目录（TrafficMonitor 常见 32 位版本请使用 `x86`）。
3. 重新启动 TrafficMonitor，在「显示设置」中勾选需要的显示项即可。

> 从早期版本升级的用户，可直接删除 `plugins` 目录中旧版的 `AgyWebSync.exe`；agy 现已完全改用官方 CLI，不再依赖浏览器同步。

## 显示项与配色

插件提供 4 组显示项（Codex + 3 组 agy 视图，agy 视图共享同一次查询）：

| 分组 | 说明 |
| --- | --- |
| **Codex** | Codex 的 5h 与周额度 |
| **agy Gemini** | 固定显示 agy 的 Gemini 组额度 |
| **agy Claude/GPT** | 固定显示 agy 的 Claude/GPT 组额度 |
| **agy 使用较多** | 按 5h 和周窗口分别自动挑选已用比例更高的一组 |

每组均包含 6 个可选显示项：`5h 额度`、`周额度`、`5h 刷新时间`、`周额度刷新时间`、`5h 两行块`、`周额度两行块`。

- **倒计时格式**：5h 窗口精确到分钟（如 `3h 25m`），周窗口显示天和小时（如 `1d 21h`）。没有重置时间时显示 `—`，缺少该窗口时显示 `N/A`。
- **排版建议**：在任务栏并排放置多个两行块时，建议在 TrafficMonitor 中将显示项排列方式设为「水平排列」。
- **悬浮详情**：鼠标悬停在插件上会依次列出 Codex、agy Gemini、agy Claude/GPT 的 5h 与周额度（未启用 agy 时自动隐藏；使用独立 agy 账号时会一并显示当前账号名称）。
- **配色与告警**：
  - 正常状态下，agy 的窗口标签（`5h` / `week`）为蓝色，数字为白色；**Gemini 的 `%` 为白色，Claude/GPT 的 `%` 为橙色**，「使用较多」跟随当前胜出分组的配色。
  - 当实际已用比例 **超过 80%** 时变为**黄底**，**超过 90%** 时变为**红底**（按未取整的原始百分比判断，因此实际 90.1% 虽显示为 `90%` 也会触发红底）。
  - 无论显示模式选「剩余量」还是「使用量」，告警始终按实际使用量触发。

## 插件设置

右键任务栏中的 TrafficMonitor →「插件管理」→ 选中 **Codex Quota** →「选项」，可调整：

- **显示内容**：切换显示「剩余量」或「使用量」（对 Codex 和 agy 同时生效）。
- **查询间隔**：Codex 与 agy 独立设置，支持 `5 秒 – 30 分钟`（默认 Codex 60 秒、agy 300 秒）。
- **Codex 来源**：支持「原生 `codex.exe` CLI」或「OpenCodex 本地 API（默认 `http://127.0.0.1:10100`）」。选择 OpenCodex 时自动读取 `~/.opencodex/admin-api-token`，无需启动 `codex.exe`，并支持在设置或右键菜单「切换 Codex 账号...」中选择单号或**「账号池平均（所有可用账号）」**（自动汇总池中可用账号的平均 5h / 周额度与最快刷新时间，悬浮窗同步列出全池明细）。
- **Codex 路径**：原生 CLI 模式下留空自动检测，也可手动指定 `codex.exe` 完整路径。
- **启用 agy CLI 额度查询**：默认关闭；勾选后重启 TrafficMonitor 即可在显示项中看到 agy 分组。可额外勾选 **±10% 随机波动** 以避免固定周期轮询。
- **agy 多账号切换**：支持保留默认的 `agy` CLI 账号，也可在设置里输入名称点击「添加并登录」创建独立账号。登录会通过官方 `agy.exe` 在你的**正常默认浏览器**中打开授权页，登录态保存在仅当前用户可读写的隔离目录（`%LOCALAPPDATA%\TrafficMonitor\AgyProfiles`），不会覆盖默认 `agy` 登录。后续可随时在右键菜单「切换 agy 账号...」里一键切换。

配置保存在 `%APPDATA%\TrafficMonitor\CodexQuota.ini`。需要手动拉取或切号时，可在插件右键菜单点击「立即刷新额度」、「切换 Codex 账号...」或「切换 agy 账号...」。

## Antigravity (agy) 故障排查

启用 agy 后，插件会在后台静默执行 `agy -p /usage --output-format json`（自动适配 Windows 系统代理，优先查找 `%LOCALAPPDATA%\agy\bin\agy.exe` 及 `PATH`）。若任务栏出现异常状态，可对照下表排查：

| 显示状态 | 含义与处理方式 |
| --- | --- |
| `CLI` | 未找到 `agy.exe`，请确认已安装官方 Antigravity CLI |
| `ACCT` | 当前选中的独立 agy 账号目录缺失，请在设置中重新选择或添加账号 |
| `PROXY` | 读取 Windows 系统代理失败，请检查系统代理配置 |
| `TIME` | 查询超时，请检查网络或代理连通性 |
| `DATA` | CLI 返回了无法解析的内容，建议更新 `agy` 到最新版本 |
| `ERR` | `agy` 执行失败，可在终端手动运行 `agy -p /usage --output-format json` 查看具体报错或重新登录 |

如需进一步排查，可在插件右键菜单打开诊断日志（`%LOCALAPPDATA%\TrafficMonitor\CodexQuota.log`，满 1 MiB 自动轮换，仅记录耗时与错误类别，不记录账号信息、凭据或原始输出）。

## 从源码构建

需要 **MSVC C++ Build Tools (x86 / x64)** 与 **Windows SDK**，在仓库根目录直接运行：

```bat
build.cmd
```

脚本会自动检测 VS 工具链（也支持通过 `VSROOT` 或 `.tools\msvc` 指定工具链），编译 `x86` 和 `x64` 两个架构的 DLL，并运行内置的额度解析、插件生命周期及 GDI 渲染测试。

## 开源许可

原创代码基于 [MIT License](LICENSE) 开源。随仓包含的 TrafficMonitor 插件接口头文件与 `nlohmann/json` 分别保留各自上游许可（见 `TrafficMonitor-LICENSE` 与 `nlohmann-json-LICENSE`）。
