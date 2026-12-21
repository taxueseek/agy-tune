# agy-tune

[English](README.md) | **中文** | [日本語](README.ja.md)

**面向 Google Antigravity（`agy` CLI 与 Desktop）的统一原生 C99（~2 ms）性能优化、省 Token、安全守卫与环境诊断插件。**

*消除上下文膨胀、修复冷启动首轮盲探、~2 ms 拦截大文件读取与高危命令、~8 ms 完成全套环境与会话诊断，零外部依赖。*

---

## v1.6.0 核心改进

- **分层 `read_file` 预算（第一性原理止损）**：将无行号盲读与定向切片读分层——未传行号的盲读限 `300L / 12 KiB`（超限自动裁剪至 200 行内），显式传 `StartLine`/`EndLine` 的定向读放宽至 `400L / 18 KiB`，避免为省少量缓存 token 而强拆一次 `~6–8s` TTFT 往返。
- **模块化 C99 内核与奥卡姆瘦身**：将 2,868 行单体 `scripts/context_guard.c` 拆分为 8 个自明模块（`src/`：`common.c`、`guard_read.c`、`guard_cmd.c`、`session.c`、`diag_doctor.c`、`diag_audit.c`、`ledger.c`、`main.c`），仍编译为单个 `~166 KB` 零依赖原生二进制；移除冗余 `run.py`、`bin/context-guard` 软链与低相关 `ssd_audit.py`，非 C 脚本精简 45%。
- **零 fork 富快照与 `agy-fast` 共存自退让**：`SessionStart` 在 `~2.4 ms` 内直读 `.git/logs/HEAD`（近 3 条 commit）与 `Makefile` 顶层 targets，严格按 UTF-8 字符边界截断（彻底消除中文半字截断）；检测到已启用 `agy-fast` 时默认自动退让（`-99.7%` 重复快照字节，可设 `AGY_TUNE_SNAPSHOT=force` 覆盖）。
- **双账本审计与全栈环境体检**：`audit` 新增耗时与轮次归因账本（单工具轮次比、连续同类空轮、只读 Shell 占比、空 UI 进度轮、缓存断档主因）；`doctor` 新增 CLI/Desktop 停用插件残留 MCP 扫描、多插件共存冲突提示、原生 C `--storage` 存储盘点，且 `--clean-safe` 一并清理超期（`>7d >=10MB`）`task-*.log`。
- **统一自明配置与提示**：统一收敛至 `AGY_TUNE_*` 环境变量（保留全部 `AGY_CONTEXT_GUARD_*` 旧别名并在 `status` 提示），所有拦截理由直接给出触发阈值、覆盖变量与下一步动作。

---

## 实测对比（macOS arm64）

| 指标 | 改进前 | 改进后（v1.4.0） | 变化 |
| :--- | :--- | :--- | :--- |
| 4 项诊断工作流（`doctor`+`audit`+`status`+`ledger`） | 111.4 ms（`run.py` 4 次串行） | **8.2 ms**（直调 `bin/agy-tune check`） / **10.9 ms**（`run.sh`） | **提速 10.3x–13.6x** |
| 环境体检（`doctor --workspace`） | 35.1 ms（`doctor.py`） | **8.6 ms**（`run.sh`） | **提速 4.1x** |
| 守卫状态（`status`） | 15.6 ms（`run.py`） / 35.3 ms（`cli.js`） | **2.5 ms**（直调 C） / **5.7 ms**（`run.sh`） | **提速 2.7x–14.0x** |
| `read_file` 守卫（交错 A/B，20 次采样） | 27.6 ms（Python） | **2.3 ms**（原生 C99） | **提速 12.0x（-91.7%）** |
| 空转 `Stop` Hook（默认未开启自动压缩） | 4.0 ms/轮 | **0 ms/轮**（默认禁用，按需开启） | **彻底归零** |
| 多文件探索峰值上下文（同题 A/B） | 79.9k tokens | **44.2k tokens** | **-44.8%** |
| 非 C 脚本与测试代码量 | 2,942 行 | **1,024 行** | **-65.2%** |

---

## 快速安装

> **支持平台**：**macOS、Linux 与 WSL**，目前暂不支持原生 Windows（cmd / PowerShell）。
>
> **安装提速说明**：安装后编译内置的零依赖 C99 引擎（`scripts/build-native.sh`，执行 `npx -y agy-tune install` 时会自动完成），可将单次 Hook 延迟从 Python 兜底的 `~26 ms` 降至 **`~2.2 ms`（提速 10 倍以上）**；若本机暂无 C 编译器，Hook 会自动无感回退至 `scripts/fallback.py`。

```bash
# 推荐：一键安装插件、编译原生 C99 引擎（~2.2 ms）并启用
npx -y agy-tune install

# 或通过 Antigravity CLI 安装（执行一次 build-native.sh 即可解锁 ~2.2 ms 原生速度）
agy plugin install https://github.com/taxueseek/agy-tune
sh ~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

---

## 常用命令

```bash
# 1. 一键全量基线体检（单进程完成 doctor + audit + status + ledger，~8-11 ms）
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent

# 2. 查看状态、免重启暂停/恢复守卫、Skill ROI 二维体检、SSD 审计与安全清理
npx -y agy-tune status
npx -y agy-tune pause && npx -y agy-tune resume
npx -y agy-tune doctor --workspace "$PWD" --skill-roi --days 30
npx -y agy-tune doctor --workspace "$PWD" --storage
npx -y agy-tune doctor --workspace "$PWD" --clean-safe

# 3. 按需开启或关闭 ACP 自动压缩（默认关闭以保持 0 ms Stop 开销）
npx -y agy-tune compact --dry-run
npx -y agy-tune compact --enable   # 写哨兵并启用 Stop Hook（无需环境变量）；--disable 同时撤销

# 4. 交错 A/B 基准测试与调优账本
npx -y agy-tune bench guard --samples 20
npx -y agy-tune ledger show
```

---

## 环境变量

| 变量（统一 `AGY_TUNE_*`，兼容旧 `AGY_CONTEXT_GUARD_*`） | 默认值 | 说明 |
| :--- | :--- | :--- |
| `AGY_TUNE_READ_MAX_LINES` | 盲读 `300` / 定向 `400` | 单次 `read_file` 允许的最大行数或切片跨度 |
| `AGY_TUNE_READ_MAX_BYTES` | 盲读 `12288` / 定向 `18432` | 单次 `read_file` 允许的最大字节数（12 KiB / 18 KiB） |
| `AGY_TUNE_DEDUP_SEC` | `-1` | `-1` 为会话级去重直到压缩；`0` 关闭；正数为秒级时间窗 |
| `AGY_TUNE_READ_MODE` | `clamp` | `clamp`（默认，通过原生 `overwrite` 自动裁剪为不超过 200 行且不超过字节上限）或 `deny`（硬拦截） |
| `AGY_TUNE_IMG_CTX_TOKENS` | `120000` | 触发长上下文读图硬拦截的 token 阈值（设 `AGY_TUNE_ALLOW_LONG_IMG=1` 可临时放行） |
| `AGY_TUNE_CMD_GUARD` | `1` | 设为 `0` 跳过 `run_command` 安全守卫（兼容 `AGY_CMD_GUARD_DISABLE=1`） |
| `AGY_TUNE_SSD_GUARD` | `1` | 设为 `0` 跳过未重定向 daemon 写放大拦截（兼容 `AGY_SSD_GUARD_DISABLE=1`） |
| `AGY_TUNE_SAFE_RM_ROOTS` | *(空)* | 冒号分隔的额外安全目录列表，允许直接 `rm -rf` 而无需二次确认 |
| `AGY_TUNE_SNAPSHOT` | `auto` | `auto`（默认，检测到 `agy-fast` 时自动退让）、`force`（强制输出）或 `off` |
| `AGY_TUNE_POST_COMPACT` | `1` | 设为 `0` 关闭压缩后一次性工作区锚点恢复（兼容 `AGY_POST_COMPACT_DISABLE=1`） |
| `AGY_TUNE_DATA_DIR` | `PLUGIN_DATA` | 覆盖 `paused`、二进制去重/恢复环形文件、`events.jsonl` 与 `tuning-ledger.jsonl` 目录 |
| `AGY_TUNE_HOME` | `~/.gemini` | 覆盖 `doctor` 与 `audit` 扫描的 Antigravity 配置根目录（兼容 `AGY_HOME`） |
| `AGY_TUNE_APP_DATA_DIR` | *(自动探测)* | 覆盖 `AGY_TUNE_HOME` 下的应用子目录（自动探测 `antigravity-cli` 或 Desktop `antigravity`） |

---

## 生态协同（可选三层栈）

| 层级 | 工具 | 职责 |
| :--- | :--- | :--- |
| **上游本地检索** | [`argo-search`](https://github.com/taxueseek/argo)（`local-seek`） | 读取前精确定位文件与行号（`--outline`、`--count`）。 |
| **中游守卫与诊断** | **`agy-tune`**（本插件） | `read_file` 裁剪与去重、`run_command` 高危拦截、`SessionStart` 快照、`post-compact` 恢复、原生 `doctor`/`audit`/`check`。 |
| **旁路输出压缩** | [`rtk`](https://github.com/rtk-ai/rtk) | 压缩 `run_command` 冗长终端输出；与 `agy-tune` `cmd-guard` 同挂于 `PreToolUse (run_command)`，职责正交互补。 |

---

## 许可证

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
