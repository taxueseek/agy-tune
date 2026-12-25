<div align="center">

<img src="assets/logo.svg" alt="agy-tune logo" width="76" />

# agy-tune

**面向 Google Antigravity（`agy` CLI 与 Desktop）的零依赖原生 C99（~2 ms）守卫、防膨胀与全栈诊断插件**

[![Version](https://img.shields.io/github/v/tag/taxueseek/agy-tune?label=version&sort=semver&style=flat-square&color=38BDF8&labelColor=0F172A)](#更新日志)
[![npm](https://img.shields.io/npm/v/agy-tune?style=flat-square&logo=npm&logoColor=white&color=CB3837&labelColor=0F172A)](https://www.npmjs.com/package/agy-tune)
[![Native C99](https://img.shields.io/badge/engine-C99%20~2ms-22C55E?style=flat-square&labelColor=0F172A)](#实测基准)
[![Runtime Dependencies: 0](https://img.shields.io/badge/runtime%20deps-0-38BDF8?style=flat-square&labelColor=0F172A)](#工作原理)
[![Platforms](https://img.shields.io/badge/platform-macOS%20%7C%20Linux%20%7C%20WSL-64748B?style=flat-square&labelColor=0F172A)](#快速安装)
[![MIT License](https://img.shields.io/badge/license-MIT-22C55E?style=flat-square&labelColor=0F172A)](LICENSE)

[English](README.md) · **中文** · [日本語](README.ja.md) · [快速安装](#快速安装) · [为什么选 agy-tune](#为什么选-agy-tune) · [实测基准](#实测基准) · [工作原理](#工作原理) · [定位与共存](#定位与共存) · [架构文档](docs/ARCHITECTURE.md)

</div>

<br />

**`agy-tune`** 是一个单二进制（`~166 KB`）、零外部运行时依赖的原生 C99 插件，专为 **Google Antigravity**（`agy` CLI 与 Desktop）打造。它在 `~2 ms` 内完成 `read_file` 防膨胀裁剪去重与 `run_command` 安全守卫，消除冷启动盲探与压缩后失忆，并在 `~10–17 ms` 内完成全套环境与会话双账本体检：**不常驻后台进程、不强依赖 Node.js 或 Python、不向每轮上下文注入 MCP Tool Schema 前缀税**。

| 单次 Hook 延迟 | 峰值上下文（A/B） | 全栈体检（`check`） | 运行期开销 |
| :---: | :---: | :---: | :---: |
| **`~2.2 ms`**<br><sub>比 Python 快 `12×` · 比 Node `SessionStart` 快 `~22×` · 空转 `Stop` = `0 ms`</sub> | **`-44.8%`**<br><sub>`79.9k → 44.2k` tokens · 分层裁剪 + 会话去重 + `≥120k` 读图拦截</sub> | **`~8–17 ms`**<br><sub>单进程完成 `doctor`+`audit`+`status`+`ledger` · 提速 `10.3×–13.6×`</sub> | **`0 依赖 / 0 MCP`**<br><sub>单个 `~166 KB` C99 二进制 · 零常驻进程 · 零 MCP Schema 税</sub> |

---

## 快速安装

> **支持平台**：**macOS、Linux 与 WSL**，目前暂不支持原生 Windows（cmd 与 PowerShell）。
>
> **零依赖原生提速**：编译内置的 C99 引擎（`scripts/build-native.sh`，执行 `npx -y agy-tune install` 时会自动完成），可将单次 Hook 延迟从 Python 兜底的 `~26 ms` 降至 **`~2.2 ms`（提速 10 倍以上）**。若本机无 C 编译器，Hook 会自动无感回退至 `scripts/fallback.py`。

### 一行命令安装（推荐）

```bash
npx -y agy-tune install
```

### 立即体检验证（`~10 ms`）

```bash
npx -y agy-tune status
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent
```

<details>
<summary>更多安装、免重启暂停恢复与重编方式</summary>

#### 通过 Antigravity CLI 安装
```bash
agy plugin install https://github.com/taxueseek/agy-tune
sh ~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

#### 免重启会话随时暂停与恢复守卫
```bash
npx -y agy-tune pause    # 写入哨兵，守卫 <0.05 ms 直接放行
npx -y agy-tune resume   # 立即恢复守卫
```

#### 修改源码后手动重编原生引擎
```bash
sh ~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

</details>

---

## 为什么选 `agy-tune`

Antigravity 慢和贵通常来自两条正交主线：**上下文与 Token 膨胀**、以及**隐蔽的运行期与环境拖累**。`agy-tune` 直接在 Hook 与本地诊断层用第一性原理逐项止损，且不引入额外常驻成本：

| 常见痛点 | Antigravity 真实代价 | `agy-tune` 的第一性原理解法 |
| :--- | :--- | :--- |
| **盲读整文件、重复读与过紧裁剪** | 盲读与压缩文件瞬间撑爆上下文；但若对定向切片切得过死，反而多拆出一次 `~6–8 s` 的 TTFT 往返 | **分层 `read_file` 预算**：无行号盲读限 `300L / 12 KiB`（自动裁剪至 `<=200L`），显式传行号的定向读放宽至 `400L / 18 KiB`；叠加**会话级去重 v2**（部分重叠自动裁剪、压缩时自动清缓存） |
| **长上下文（`>=120k`）直接读图** | 高上下文主会话直接塞入截图，引发吞吐骤降与缓存抖动 | 上下文达 `120k` 后硬拦截直接读图（`PNG`/`JPG`/`WEBP`/`GIF`/`BMP`），引导委派子代理只返回文本，普通代码读取 `0` 开销 |
| **误删、泄密与后台日志写爆 SSD** | 误执行 `rm -rf`、打印 `.env` 或密钥、未经确认 `git push`/`tag`，以及未重定向后台日志引发 `O(T^2)` SSD 写放大 | **`~1.9 ms` 确定性 `cmd-guard`**：穿透 `sudo`/`env`/`sh -c`/`$()` 至深度 3，追踪 `mktemp` 与 scratch 安全变量消除误报，自动拦截未重定向后台任务写放大 |
| **冷启动盲探与压缩后失忆** | 开局前几轮浪费在 `ls`/`git status`；会话压缩后忘记刚才改到哪几个文件 | **零 fork `~2.4 ms` `SessionStart`**（直读 `.git/HEAD`、`.git/logs/HEAD` 近 3 条 commit、`Makefile` targets 与 UTF-8 安全目录树）+ **单文件 64 槽位 `post-compact`** 一次性文件锚点恢复 |
| **前缀膨胀、僵尸 MCP 与空轮盲区** | 停用插件残留 MCP 缓存、低 ROI Skill、冗余规则和串行单工具轮次长期吞噬配额却看不见 | **双账本 `audit`**（Token 账本 + 耗时与轮次归因账本）+ **全栈 `doctor`**（静态前缀、多插件共存冲突、CLI 与 Desktop 残留停用 MCP 扫描、Skill ROI 二维矩阵、原生 `--storage` 与 `--clean-safe`） |

---

## 实测基准

以下数据全部来自 **macOS arm64** 本机真实工作区与真实 Antigravity 会话日志实测。

### 核心性能实测

| 指标 | 基线对比 | `agy-tune`（原生 C99） | 实测提升 |
| :--- | :--- | :--- | :--- |
| `read_file` 守卫（交错 A/B，20 次采样） | 27.6 ms（Python） | **2.2 ms**（P50） | **提速 12.0×（-91.7%）** |
| `run_command` 安全守卫（P50） | — | **1.9 ms** | 确定性本地拦截 |
| `SessionStart` 启动快照（P50） | 52.9 ms（Node.js Hook） | **2.4 ms**（零 fork C99） | **提速 22.5×** |
| 4 项诊断全流程（`doctor`+`audit`+`status`+`ledger`） | 111.4 ms（`run.py` × 4） | **8.2 ms**（轻量）/ **16.6 ms**（545 会话重环境） | **提速 10.3×–13.6×** |
| `audit --since 7d` 温缓存（Token + 耗时双账本） | — | **4.0 ms**（P50） | 二进制缓存增量扫描 |
| `doctor --storage`（DB + 545 会话 + 1,484 日志） | — | **10.9 ms**（原生 C99） | 替代外置 Python 脚本 |
| 空转 `Stop` Hook（默认关闭自动压缩） | 4.0 ms/轮 | **0 ms/轮**（默认禁用） | **彻底归零** |
| 多文件探索峰值上下文（同题 A/B） | 79.9k tokens | **44.2k tokens** | **-44.8%** |

### v1.5.0 → v1.5.1 同机 A/B 实测对比

| 测试项 | `v1.5.0` | `v1.5.1` | 改善效果 |
| :--- | :--- | :--- | :--- |
| 定向切片读（`StartLine=1, EndLine=350`，14.3 KB） | 被裁为 `1–200`（多拆 1 轮 `~6–8 s` TTFT） | **完整放行**（定向档 `400L / 18 KiB`） | 消除无谓二次往返 |
| `guard` 延迟（20 次采样 P50 / 均值） | `2.41 ms / 6.02 ms` | **`2.22 ms / 3.04 ms`** | 中位与尾延迟同步下降 |
| `SessionStart` 独立运行（多仓真实工作区） | `2.37 ms`（存在中文半字截断、无 commit/targets） | **`2.35 ms`**（含近 3 条 commit、`Makefile` targets、合法 UTF-8） | 同耗时下信息密度显著提高 |
| `SessionStart` 与 `agy-fast` 同装共存 | `2.29 ms` / `860 B` 重复快照 | **`1.58 ms` / `3 B`**（自动退让） | **重复启动字节 -99.7%** |
| `doctor` 停用插件残留 MCP 与共存检查 | 未检测（`0`） | **实时检出**（CLI 与 Desktop 残留缓存 + 双 Hook 提醒） | 直接给出可逆清理建议 |
| `audit --since 7d` 耗时与轮次归因 | 仅 Token 账本 | **Token + 耗时轮次双账本**（单工具占比、只读 Shell、空 UI 轮、缓存断档主因） | 看清「慢在哪」而不止「费多少」 |

---

## 定位与共存

`agy-tune` 与 MCP 批处理加速插件（例如 [`agy-fast`](https://github.com/INK-Q/agy-fast)）解决的是**正交瓶颈**。你可以只装零依赖的 `agy-tune`，也可以与它们无冲突叠加使用：

| 维度 | `agy-tune`（原生 C99 守卫与全栈治理） | MCP 批处理加速插件（如 `agy-fast`） |
| :--- | :--- | :--- |
| **核心解决的问题** | 运行期硬守卫（`read_file`、`run_command`、`>=120k` 读图）、防膨胀、压缩后恢复、环境与双账本诊断 | 通过常驻本地 MCP 把多步搜索、编辑与校验合并为单次工具调用，减少 LLM 轮次 |
| **运行时与体积** | 单个 `~166 KB` C99 二进制，**0 外部依赖**，**0 后台常驻进程** | 常驻 Node.js >= 20 Stdio MCP 进程 |
| **前缀 Token 税** | **`0` 个 MCP Schema**（`rules/AGENTS.md` 不足 `1.1 KB`） | 每轮前缀携带多个热加载 MCP Schema 与路由规则 |
| **短生命周期 Hook 耗时** | **`~1.9–2.4 ms`**（零 fork C99） | `~48–53 ms`（Node.js 进程冷启动） |
| **诊断覆盖面** | 全栈体检（`doctor`+`audit`+`status`+`ledger`+`--skill-roi`+`--storage`+`--clean-safe`），`~10–17 ms` | 插件自检（`~297 ms`）与离线日志基准 |
| **同装共存策略** | 自动检测已启用的 `agy-fast` 并默认退让 `SessionStart`（`AGY_TUNE_SNAPSHOT=auto`，重复字节 `-99.7%`）；叠加规则过胖时给出预警 | 同装时建议给 `agy-fast` 开启 `--rules-profile compact` |

---

## 工作原理

```mermaid
flowchart LR
  Agent["Agent 会话\n(CLI / Desktop)"] --> Rules["rules/AGENTS.md\n(极简低 Token 规则 <1.1 KB)"]
  Agent --> Hooks["hooks.json -> bin/agy-tune\n(模块化 C99 ~166 KB, ~2 ms | fallback.py)"]
  Hooks --> SS["SessionStart\n(零 fork commits/Makefile/目录树 | 自动退让 agy-fast)"]
  Hooks --> RG["PreToolUse: read_file\n(盲读 300L/12KiB · 定向 400L/18KiB · 去重 v2 · >=120k 读图拦截)"]
  Hooks --> CG["PreToolUse: run_command\n(高危 rm / 密钥 / git / SQL / 远程管道 / 后台 SSD 写放大)"]
  Hooks --> PC["PreInvocation: post-compact\n(64 槽位二进制环 -> 一次性文件锚点恢复)"]
  User["用户 / run.sh"] --> Diag["check | doctor (--storage --skill-roi --clean-safe)\naudit (Token + 耗时双账本) | status | pause | resume | ledger"]
```

1. **低 Token 规则（`rules/AGENTS.md`）**：全文不足 `1.1 KB`，约束先定位行号再读取、按分层切片读、合并命令、重定向后台日志、结论先行。
2. **模块化零依赖 C99 引擎（`src/` → `bin/agy-tune`）**：
   - **`src/guard_read.c`**：分层 `read_file` 预算（盲读 `300L / 12 KiB`、定向 `400L / 18 KiB`）、字节适配 `overwrite` 裁剪（`<=200L`）、会话级去重 v2、`>=120k` 长上下文读图拦截、`<0.05 ms` 暂停哨兵，所有拦截理由直接给出阈值与覆盖变量。
   - **`src/guard_cmd.c`**：确定性 `run_command` 安全守卫（拦截关键路径 `rm` 与密钥打印；对工作区根 `rm`、远程脚本管道、`git push`/`tag`/`reset --hard`/`clean -f`、破坏性 SQL 强制二次确认；穿透 `sudo`/`env`/`sh -c`/`$()` 至深度 3；追踪 `mktemp`/scratch 安全变量；拦截未重定向 daemon 写放大）。
   - **`src/session.c`**：零 fork `session-start`（分支、近 3 条 commit、`Makefile` targets、UTF-8 安全树与 `agy-fast` 自退让）与单文件环形 `post-compact`（`restore-state.bin`）。
   - **`src/diag_doctor.c` 与 `src/diag_audit.c`**：原生全栈 `doctor`（前缀膨胀、反模式提示词、CLI 与 Desktop 停用插件残留 MCP 缓存、多插件共存检查、Skill ROI 二维矩阵、`--storage` 与 `--clean-safe`）及二进制缓存双账本 `audit`。
3. **按需开启的 ACP 自动压缩**：默认关闭以保持 `0 ms` 空转 `Stop` 开销，可随时用 `npx -y agy-tune compact --enable|--disable` 启停。

---

## 常用命令

```bash
# 1. 一键全量基线体检（单进程完成 doctor + audit + status + ledger，~10–17 ms）
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent

# 2. 查看状态、免重启暂停恢复、Skill ROI 二维矩阵、存储盘点与安全清理
npx -y agy-tune status
npx -y agy-tune pause && npx -y agy-tune resume
npx -y agy-tune doctor --workspace "$PWD" --skill-roi --days 30
npx -y agy-tune doctor --workspace "$PWD" --storage
npx -y agy-tune doctor --workspace "$PWD" --clean-safe

# 3. 按需开启或关闭 ACP 自动压缩（默认关闭，0 ms Stop 开销）
npx -y agy-tune compact --dry-run
npx -y agy-tune compact --enable   # 写哨兵并启用 Stop Hook；--disable 同步撤销

# 4. 交错 A/B 基准测试与调优账本
npx -y agy-tune bench guard --samples 20
npx -y agy-tune ledger show
```

---

## 环境变量

全部配置统一收敛至 `AGY_TUNE_*`（继续兼容旧 `AGY_CONTEXT_GUARD_*` 与 `AGY_*` 别名，并在 `agy-tune status` 中提示）。

| 变量 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `AGY_TUNE_READ_MAX_LINES` | 盲读 `300` / 定向 `400` | 单次 `read_file` 允许的最大行数或切片跨度 |
| `AGY_TUNE_READ_MAX_BYTES` | 盲读 `12288` / 定向 `18432` | 单次 `read_file` 允许的最大字节数（`12 KiB` / `18 KiB`） |
| `AGY_TUNE_READ_MODE` | `clamp` | `clamp`（默认，原生 `overwrite` 裁剪至 `<=200L` 且不超字节预算）或 `deny`（硬拦截） |
| `AGY_TUNE_DEDUP_SEC` | `-1` | `-1` 为会话级去重直到压缩；`0` 关闭；正数为秒级窗口 |
| `AGY_TUNE_IMG_CTX_TOKENS` | `120000` | 触发长上下文读图硬拦截的 token 阈值（设 `AGY_TUNE_ALLOW_LONG_IMG=1` 临时放行） |
| `AGY_TUNE_CMD_GUARD` | `1` | 设为 `0` 跳过 `run_command` 安全守卫（兼容 `AGY_CMD_GUARD_DISABLE=1`） |
| `AGY_TUNE_SSD_GUARD` | `1` | 设为 `0` 跳过未重定向 daemon 写放大拦截（兼容 `AGY_SSD_GUARD_DISABLE=1`） |
| `AGY_TUNE_SAFE_RM_ROOTS` | *(空)* | 冒号分隔的额外安全目录列表，允许直接 `rm -rf` 而无需二次确认 |
| `AGY_TUNE_SNAPSHOT` | `auto` | `auto`（默认，检测到 `agy-fast` 时自动退让）、`force`（强制输出）或 `off` |
| `AGY_TUNE_POST_COMPACT` | `1` | 设为 `0` 关闭压缩后一次性锚点恢复（兼容 `AGY_POST_COMPACT_DISABLE=1`） |
| `AGY_TUNE_DATA_DIR` | `PLUGIN_DATA` | 覆盖 `paused`、二进制环、`events.jsonl` 与 `tuning-ledger.jsonl` 目录 |
| `AGY_TUNE_HOME` | `~/.gemini` | 覆盖 `doctor` 与 `audit` 扫描的 Antigravity 配置根目录（兼容 `AGY_HOME`） |
| `AGY_TUNE_APP_DATA_DIR` | *(自动探测)* | 覆盖 `AGY_TUNE_HOME` 下的应用子目录（自动识别 `antigravity-cli` 或 Desktop `antigravity`） |

---

## 生态协同（可选组合栈）

| 层级 | 工具 | 职责 |
| :--- | :--- | :--- |
| **上游本地检索** | [`argo-search`](https://github.com/taxueseek/argo)（`local-seek`） | 读取前精确定位文件与行号（`--outline`、`--count`）。 |
| **运行期守卫与诊断** | **`agy-tune`**（本插件） | `~2 ms` 分层 `read_file` 守卫、`cmd-guard`、零 fork `SessionStart`、`post-compact` 恢复、`~10–17 ms` 全栈 `doctor`/`audit`/`check`。 |
| **可选批处理 MCP** | [`agy-fast`](https://github.com/INK-Q/agy-fast) | 常驻 Node.js 批处理搜索、编辑与校验；同装时 `agy-tune` 自动退让启动快照，零冲突共存。 |
| **旁路输出压缩** | [`rtk`](https://github.com/rtk-ai/rtk) | 压缩冗长 `run_command` 终端输出，与 `cmd-guard` 正交互补。 |

---

## 更新日志

### v1.6.0
- **第一性原理 `read_file` 止损与 Antigravity CLI 1.6.4 多模态适配**：无行号多行 UTF-8 文本（`<=300L` 且 `>12 KiB`）改为按字节预算平滑裁剪，彻底消除「dense/minified」误拦（实测消除 10/11 真实运行拒读重试）；超长定向切片按 `400L / 18 KiB` 单调裁剪、移除 `400→200` 断崖并合并单遍扫描（耗时 `-9.0%`）；完整识别 CLI 1.6.4 多模态参数与非文本格式（`.docx`/`.xlsx`/`.pptx`/`.heic`/`.webm` 等），绝不向非文本注入 `StartLine`/`EndLine`（`.heic`/`.heif` 纳入 `>=120k` 长上下文读图拦截）。
- **子代理 `SessionStart` 自动退让**：识别 CLI 1.6+ 与 App 2.42+ 的 `rootConversationId != conversationId`，在子代理与 `/swarm` 工作节点默认返回 `{}`（注入字节 `-99.8%`、延迟 `-24.1%`，可用 `AGY_TUNE_SNAPSHOT=force` 强制开启）。
- **CLI + App 双端适配与 `cmd-guard` 零误报增强**：从 `transcriptPath`/`artifactDirectoryPath` 动态识别运行端（`antigravity-cli`/`antigravity`/`antigravity-ide`），三端 `brain/*/scratch` 均自动放行；精准放行 `git tag --sort`/`--contains`/`-v` 等只读查询；将 SQL `DROP`/`TRUNCATE` 拦截下沉至分段检查，避免 `rg`/`grep`/`git commit` 误报。
- **多端存储透视与诊断对齐**：`doctor --storage --surface cli|app|ide|all` 新增 `conversations/` 与 `conversations_precompact/` 统计及 CLI 1.6.4 原生 `agy conversations compact|clean` 建议；补充扫描工作区 `.agents/hooks.json`；修正 CLI 1.6+ `disabled: true` MCP 提示口径；`audit` 超标口径对齐 `300L`/`400L` 分层预算（二进制仅增加 `+8 B`）。

### v1.5.1
- **分层 `read_file` 预算（第一性原理止损）**：区分无行号盲读（`300L / 12 KiB`，自动裁剪至 `<=200L`）与显式行号定向读（`400L / 18 KiB`），避免强拆出额外 `~6–8 s` TTFT 往返。
- **模块化 C99 内核与奥卡姆瘦身**：将 2,868 行单体拆分为 `src/` 下 8 个自明 C99 模块，仍编译为单个 `~166 KB` 零依赖二进制；移除冗余 `run.py`、`bin/context-guard` 与 `ssd_audit.py`（非 C 脚本精简 45%）。
- **零 fork 富快照与 `agy-fast` 自退让**：`SessionStart` 在 `~2.4 ms` 内直读近 3 条 commit 与 `Makefile` targets，按 UTF-8 字符边界安全截断；检测到已启用 `agy-fast` 时默认自动退让（`-99.7%` 重复启动字节）。
- **双账本 `audit` 与全栈 `doctor`**：`audit` 新增耗时与轮次归因账本；`doctor` 新增 CLI 与 Desktop 停用插件残留 MCP 扫描、多插件共存检查、原生 C `--storage` 与 `--clean-safe` 超期大日志清理。
- **统一自明 `AGY_TUNE_*` 配置**：收敛全部环境变量并保留旧别名提示，所有拦截理由直接给出阈值与覆盖变量。

<details>
<summary>历史版本：v1.5.0</summary>

- 会话级去重 v2 与真实节省字节统计；`>=120k` 长上下文读图硬拦截；单文件 64 槽位 `post-compact` 环形恢复；`cmd-guard` 临时变量追踪与后台任务 SSD 写放大保护；`doctor --skill-roi` 二维矩阵与 CLI/Desktop 自动探测。

</details>

## 许可证

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
