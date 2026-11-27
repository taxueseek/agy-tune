# agy-tune

**Antigravity (`agy` CLI 与桌面端) 省流提速、热控守卫与环境体检插件**  
*Stop context bloat, keep `read_file` guard hooks at ~4.5–7 ms with instant pause/status, avoid desktop cloud-review traps, and audit your Antigravity setup — zero external dependencies.*

---

## 工作原理 / How It Works

```mermaid
flowchart LR
  Agent["Agent Session\n(CLI / Desktop)"] --> Rules["rules/AGENTS.md\n(CLI rg / Desktop Allowlist + Short Replies)"]
  Agent --> Hook["PreToolUse: run-guard.sh\n(Zero-Fork Router)"]
  Hook --> Pause{"paused sentinel?\n(<0.05ms stat)"}
  Pause -- Yes --> Allow["allow"]
  Pause -- No --> Guard["bin/context-guard (C99 ~7ms)\nfallback: context_guard.py"]
  Guard -- "allow fast-path" --> Allow
  Guard -- "clamp / deny / dedup" --> Log["PLUGIN_DATA/events.jsonl\n(256KB rotate)"]
  User["User / Skill run.py"] --> Control["status / pause / resume\ndoctor / audit"]
  Log --> Control
```

1. **软规则防膨胀（`rules/AGENTS.md`）**：先定位再 150–200 行切片读；在 CLI 优先 `rg -n`，在 Antigravity 桌面端优先内置免审只读白名单（`grep -rn`、`git ls-files` 配 `|`），跳过 2–3 秒云端审查；末轮结论先行、不贴大段代码。
2. **毫秒级硬守卫（`PreToolUse` Hook）**：250 行与 32 KB 双上限、默认原生 `overwrite` 自动钳位至 200 行、非阻塞 `flock` 保护的 60 秒去重读缓存、`<0.05 ms` 无重启 `pause` 哨兵；`allow` 快路径零写盘，仅异常命中追加 256 KB 轮转日志供 `status` 秒级自证。
3. **离线体检与趋势审计（`doctor.py` + `audit_context_bloat.py`）**：查假禁用 MCP 僵尸进程、静态前缀 Token、重复 Skill 与会话膨胀前后趋势对比。

---

## 实测效果 / Measured Impact

基于 macOS (arm64) + `agy 1.5.14` 同题 A/B 对照实测（详参 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)）：

| 维度 / Metric | 优化前 / Before | 优化后 / After | 变化 / Delta |
| :--- | :--- | :--- | :--- |
| 宽范围多文件排查峰值上下文 | 79.9k tokens | **44.2k tokens** | **-44.8%** |
| 宽范围多文件排查新增输入 / 缓存读取 | 82.0k / 277.0k | **44.2k / 102.8k** | **-46.1% / -62.9%** |
| 50 KB 单行 minified 文件 Hook 延迟（20 次中位） | 288.1 ms (Python) | **7.2 ms (Native C)** | **-97.5%（39.8x 提速）** |
| `run-guard.sh` 零 fork 路由放行延迟（20 次中位 / p95） | 9.39 ms / 15.46 ms | **4.55 ms / 5.04 ms** | **-51.5% / -67.4%** |
| 每会话假禁用 MCP 僵尸子进程 | 1 个 / 会话 | **0** | **清零** |

---

## 1 分钟安装 / Quick Install

### 方式一：一句话让 Antigravity 帮你安装

直接把下面这句话发给 Antigravity：

```text
请帮我安装 Antigravity 完整插件 agy-tune（包含 rules、PreToolUse Hook 与 Skill）：运行 npx -y agy-tune install，装完后执行一次 status 与 doctor 确认原生 C 守卫已生效。
```

### 方式二：通过 npm / npx 一键安装（推荐，自动编译原生 C 守卫并启用）

```bash
npx -y agy-tune install
```

### 方式三：通过 `agy plugin install` 或克隆

```bash
agy plugin install https://github.com/taxueseek/agy-tune
# 可选：0.2 秒编译原生 C 二进制（不编译则自动走纯标准库 Python 3 兜底）
~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

---

## 日常运维与体检 / Control & Diagnostics

```bash
# 1. 秒级查看守卫模式（Native C / Python）、暂停态与最近拦截/钳位记录
npx -y agy-tune status

# 2. 无需重启会话，临时暂停 / 恢复 read_file 守卫
npx -y agy-tune pause
npx -y agy-tune resume

# 3. 环境体检（假禁用 MCP、静态前缀 Token、重复 Skills、Hook 状态）
npx -y agy-tune doctor --workspace "$PWD"

# 4. 审计历史会话上下文膨胀、工具输出占比与前后周期趋势
npx -y agy-tune audit --since 2026-11-01
```

在 Antigravity 对话中也可直接点选插件面板的推荐提示词，或直接说「检查 agy-tune 状态」「暂时暂停 agy-tune 守卫」「用 agy-tune 检查并优化当前环境」。内置 Skill 通过自定位入口 `skills/agy-tune/scripts/run.py` 执行，不依赖固定安装目录。

---

## 配置项 / Environment Variables

| 变量 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `AGY_CONTEXT_GUARD_MAX_LINES` | `250` | 单次 `read_file` 允许的最大行数 / 切片跨度 |
| `AGY_CONTEXT_GUARD_MAX_BYTES` | `32768` | 单次 `read_file` 允许的最大字节数（覆盖无范围与带范围单行 minified 大文件） |
| `AGY_CONTEXT_GUARD_DEDUP_SEC` | `60` | 同一会话内未修改文件同区间（或子区间）重复读取拦截窗口（秒，`0` 关闭；按会话 ID 隔离，文件 `mtime`/`size` 变更后自动放行） |
| `AGY_CONTEXT_GUARD_IMAGE_KB` | `400` | 长上下文读图熔断阈值（`transcript.jsonl` 达该 KB 阈值后禁止主会话直接 `read_file` 图片，防 Prompt Cache 失效；`0` 关闭） |
| `AGY_CONTEXT_GUARD_MODE` | `clamp` | 超行处理模式：`clamp`（默认，通过 Antigravity 原生 `overwrite` 自动钳位至 200 行并当场放行，省 1 轮重试推理）；`deny`（硬拦截） |
| `AGY_CONTEXT_GUARD_DATA_DIR` | `PLUGIN_DATA` | 覆盖 `paused` 哨兵、去重缓存与 `events.jsonl` 的落盘目录（默认依次取 `PLUGIN_DATA`、`$TMPDIR/agy-tune-data-<uid>`） |
| `AGY_HOME` | `~/.gemini` | 覆盖 `doctor.py` / `audit_context_bloat.py` 的诊断根目录 |

---

## 推荐三层协同组合（可选）/ Optional MECE Stack

| 层级 | 工具 | 职责与安装 |
| :--- | :--- | :--- |
| **上游本机精准定位** | [`argo-search`](https://github.com/taxueseek/argo) 内置 `local-seek` | `argo seek --outline` 抽大纲、`--dot` 穿透软链与隐藏目录、`--count` 先统计命中。安装：`npx -y argo-search` |
| **中游读文件守卫与体检** | **`agy-tune`**（本插件） | `read_file` 250 行与 32 KB 硬守卫（~4.5 ms）、无重启热控、反膨胀规则、环境体检与趋势审计。安装：`npx -y agy-tune install` |
| **旁路终端输出压缩** | [`rtk`](https://github.com/rtk-ai/rtk) | 压缩 `run_command` 终端输出噪音，与 `agy-tune` 作用于互斥工具，零冲突。 |

---

## 兼容范围与局限 / Scope & Limitations

- **已验证平台**：macOS (arm64) 已通过 C/Python 一致性单测、精简 `PATH=/usr/bin:/bin` 隔离冒烟（`scripts/smoke.sh`）与真实会话验证；Linux 兼容 POSIX Shell 与 `flock`；Windows 暂不支持 POSIX `run-guard.sh` 入口与 `flock` 锁。
- **CLI 与桌面端差异**：`PreToolUse` 守卫与 `rules/AGENTS.md` 同时适用于 `agy` CLI 与 Antigravity 桌面端；桌面端存在内置云端审查白名单，规则已针对只读检索提示优先免审命令，但白名单随桌面版更新可能变化。`audit_context_bloat.py` 默认扫描 `~/.gemini/antigravity-cli/brain/` 会话日志。
- **隐私与数据边界**：完全本地离线运行，零外部网络请求、零额外模型调用；`events.jsonl` 仅记录时间戳、动作、文件名 basename 与行号区间，不保存文件内容，且达 256 KB 自动轮转。

---

## 卸载与回滚 / Uninstall

```bash
npx -y agy-tune uninstall
# 或使用 agy 原生命令
agy plugin disable agy-tune && agy plugin uninstall agy-tune
```

---

## 项目结构 / Layout

```text
agy-tune/
├── package.json                 # npm 发布清单（npx -y agy-tune install）
├── plugin.json                  # Antigravity 原生插件清单（含 suggestedPrompts）
├── hooks.json                   # PreToolUse Hook（相对路径，零硬编码）
├── rules/AGENTS.md              # 反上下文膨胀核心规则（CLI + 桌面端白名单感知）
├── skills/agy-tune/
│   ├── SKILL.md                 # 内置体检分析与热控 Skill
│   └── scripts/run.py           # 零路径依赖自定位转发器
├── scripts/
│   ├── cli.js                   # 零依赖 Node CLI（install/uninstall/status/pause/resume/doctor/audit）
│   ├── run-guard.sh             # 零 fork 原生 C / Python 自动路由包装器（兼容精简 PATH）
│   ├── build-native.sh          # 可选本地编译脚本
│   ├── context_guard.c          # 零依赖 C99 守卫（paused 哨兵 + 非阻塞 flock + 256KB 轮转日志）
│   ├── context_guard.py         # 纯标准库 Python 兜底实现（与 C99 行为对称）
│   ├── control.py               # 运行时控制面（status / pause / resume）
│   ├── doctor.py                # 环境体检器
│   ├── audit_context_bloat.py   # 历史会话膨胀、缓存命中与等价配额审计器
│   ├── session_start.py         # SessionStart 冷启动微快照 Hook（<=1.2KB，200ms 熔断）
│   └── smoke.sh                 # 精简 PATH 隔离端到端冒烟验收
├── tests/test_agy_tune.py       # C/Python 一致性、SSOT 与控制面单测
└── docs/ARCHITECTURE.md         # 第一性原理架构与实测报告
```

## License

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
