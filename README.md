# agy-tune

**Antigravity CLI (`agy`) 省流提速与环境自检优化插件**  
*Stop context bloat, speed up `read_file` hooks to ~7 ms, eliminate fake-disabled MCP zombie processes, and audit your Antigravity setup — without changing native UX.*

---

## 为什么做 agy-tune / Why agy-tune

在长期使用 Antigravity CLI (`agy`) 做真实工程开发后，我们通过数百份历史会话日志与端到端实测，定位出 4 个最隐蔽的效率杀手：

1. **上下文爆炸（Context Bloat）**：内置 `<work_efficiently>` 催促易触发猜测性并发整文件读取，动辄在首次改代码前就把上下文推过 200k，频繁触发后端 ~140k–150k 自动压缩。
2. **单行超大文件盲区**：只按行数拦截的脚本会被 1 行 50–500 KB 的 minified JSON / 打包产物直接击穿，单次 `read_file` 灌爆上下文。
3. **Hook 延迟与假禁用 MCP 僵尸进程**：Python Hook 每次 `read_file` 冷启动耗时可达数十至数百毫秒；在 `mcp_config.json` 中写 `"disabled": true` 后，部分版本 `agy` 仍会为每个会话拉起闲置 MCP 子进程并在退出时报 `signal: terminated`。
4. **静态前缀复利税**：未停用的插件、跨目录重复 Skill 软链、与路由器重复平铺的子技能，每一轮对话都在重复消耗输入 Token 与配额。

`agy-tune` 把整套实测验证过的治理方案打包成**零外部依赖的 Antigravity 原生插件**：装上即获得软规则 + 硬守卫，并自带 `agy-tune` 体检优化 Skill，随时分析并优化你自己的环境。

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

### 方式一：通过 npm / npx 一键安装（推荐，自动编译原生 C 守卫并启用）

```bash
npx -y agy-tune install
```

也可直接调用内置体检与审计命令：

```bash
npx -y agy-tune doctor --workspace "$PWD"
npx -y agy-tune audit --since 2026-11-01
```

### 方式二：通过 `agy plugin install`

```bash
agy plugin install https://github.com/taxueseek/agy-tune
```

### 方式三：直接克隆到全局插件目录

```bash
git clone https://github.com/taxueseek/agy-tune.git ~/.gemini/config/plugins/agy-tune
```

安装后即自动生效（默认走纯标准库 Python 3 兜底，零依赖）。

### 可选：0.2 秒手动编译原生 C 二进制（使用方式二或方式三安装时）

```bash
~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

`hooks.json` 通过相对路径 `./scripts/run-guard.sh` 以零 fork 方式自动探测：存在 `bin/context-guard` 时直接 `exec` 原生 C 二进制，否则无缝回退 Python 3。

---

## 内置体检与自动优化 / Built-in Audit & Optimize

除了常驻的防爆规则与 `PreToolUse` Hook，插件内置了 `agy-tune` Skill 与两套独立诊断脚本：

```bash
# 1. 一键环境体检（查假禁用 MCP、静态前缀 Token、重复 Skills、Hook 状态、0B crash 占位）
python3 ~/.gemini/config/plugins/agy-tune/scripts/doctor.py --workspace "$PWD"

# 2. 审计历史会话上下文膨胀（首编上下文中位/p90、>3 并发读占比、超限读取）
python3 ~/.gemini/config/plugins/agy-tune/scripts/audit_context_bloat.py --since 2026-11-01
```

你也可以直接在 Antigravity 对话中说：

> 「用 `agy-tune` 检查并优化我当前的 Antigravity 环境」

Agent 会自动采集本机指标、按 MECE 拆解瓶颈、给出 2–3 套可逆方案，经你确认后安全执行并输出优化前后数据对比。

---

## 配置项 / Environment Variables

| 变量 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `AGY_CONTEXT_GUARD_MAX_LINES` | `250` | 单次 `read_file` 允许的最大行数 / 切片跨度 |
| `AGY_CONTEXT_GUARD_MAX_BYTES` | `32768` | 单次 `read_file` 允许的最大字节数（覆盖无范围与带范围单行 minified 大文件） |
| `AGY_CONTEXT_GUARD_DEDUP_SEC` | `60` | 同一会话内未修改文件同区间（或子区间）重复读取拦截窗口（秒，`0` 关闭；按会话 ID 隔离，文件 `mtime`/`size` 变更后自动放行） |
| `AGY_CONTEXT_GUARD_MODE` | `clamp` | 超行处理模式：`clamp`（默认，通过 Antigravity 原生 `overwrite` 自动钳位至 200 行并当场放行，省 1 轮重试推理）；`deny`（硬拦截） |
| `AGY_HOME` | `~/.gemini` | 覆盖 `doctor.py` / `audit_context_bloat.py` 的诊断根目录 |

---

## 推荐三层协同组合（可选）/ Optional MECE Stack

`agy-tune` 本身零外部依赖，开箱即用。若希望进一步压低搜索与终端输出的 Token 消耗，可按三层正交分工自由组合：

| 层级 | 工具 | 职责与安装 |
| :--- | :--- | :--- |
| **上游本机精准定位** | [`argo-search`](https://github.com/taxueseek/argo) 内置 `local-seek` 子技能 | 通过 `argo seek --outline` 抽大纲、`--dot` 穿透软链与隐藏目录、`--count` 先统计命中，解决「要读哪几行」。安装：`npx -y argo-search` |
| **中游读文件守卫与体检** | **`agy-tune`**（本插件） | `read_file` 250 行与 32 KB 硬守卫（~4.5 ms）、反膨胀规则、环境体检与历史日志审计。安装：`npx -y agy-tune install` |
| **旁路终端输出压缩** | [`rtk`](https://github.com/rtk-ai/rtk) | 压缩 `run_command` 终端输出噪音，与 `agy-tune` 作用于互斥工具，零冲突。 |

---

## 卸载与回滚 / Uninstall

```bash
# 通过 npx 一键停用并卸载
npx -y agy-tune uninstall

# 或使用 agy 原生命令
agy plugin disable agy-tune
agy plugin uninstall agy-tune
```

---

## 项目结构 / Layout

```text
agy-tune/
├── package.json                 # npm 发布清单（npx -y agy-tune install）
├── plugin.json                  # Antigravity 原生插件清单
├── hooks.json                   # PreToolUse Hook（相对路径，零硬编码）
├── rules/AGENTS.md              # 反上下文膨胀核心规则
├── skills/agy-tune/SKILL.md     # 内置体检分析与优化 Skill
├── scripts/
│   ├── cli.js                   # 零依赖 Node CLI（install/uninstall/doctor/audit）
│   ├── run-guard.sh             # 零 fork 原生 C / Python 自动路由包装器
│   ├── build-native.sh          # 可选本地编译脚本
│   ├── context_guard.c          # 零依赖 C99 守卫
│   ├── context_guard.py         # 纯标准库 Python 兜底实现
│   ├── doctor.py                # 环境体检器
│   └── audit_context_bloat.py   # 历史会话膨胀审计器
├── tests/test_agy_tune.py       # C/Python 一致性与诊断单测
└── docs/ARCHITECTURE.md         # 第一性原理架构与实测报告
```

## License

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
