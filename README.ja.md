<div align="center">

<img src="assets/logo.svg" alt="agy-tune logo" width="76" />

# agy-tune

**Google Antigravity（`agy` CLI・Desktop）向け ゼロ依存ネイティブ C99（~2 ms）ガード・肥大化防止・統合診断プラグイン**

[![Version](https://img.shields.io/github/v/tag/taxueseek/agy-tune?label=version&sort=semver&style=flat-square&color=38BDF8&labelColor=0F172A)](#更新履歴)
[![npm](https://img.shields.io/npm/v/agy-tune?style=flat-square&logo=npm&logoColor=white&color=CB3837&labelColor=0F172A)](https://www.npmjs.com/package/agy-tune)
[![Native C99](https://img.shields.io/badge/engine-C99%20~2ms-22C55E?style=flat-square&labelColor=0F172A)](#実測ベンチマーク)
[![Runtime Dependencies: 0](https://img.shields.io/badge/runtime%20deps-0-38BDF8?style=flat-square&labelColor=0F172A)](#アーキテクチャ)
[![Platforms](https://img.shields.io/badge/platform-macOS%20%7C%20Linux%20%7C%20WSL-64748B?style=flat-square&labelColor=0F172A)](#クイックインストール)
[![MIT License](https://img.shields.io/badge/license-MIT-22C55E?style=flat-square&labelColor=0F172A)](LICENSE)

[English](README.md) · [中文](README.zh.md) · **日本語** · [インストール](#クイックインストール) · [実測ベンチマーク](#実測ベンチマーク) · [共存設計](#直交設計と共存) · [アーキテクチャ](docs/ARCHITECTURE.md)

</div>

<br />

**`agy-tune`** は、単一バイナリ（`~166 KB`）・外部ランタイム依存ゼロの C99 プラグインです。`read_file` の階層化予算制御・重複排除と `run_command` の安全ガードを **`~2 ms`** で実行し、環境診断とセッション監査（トークン＋レイテンシ二重台帳）を **`~10–17 ms`** で完結します。常駐プロセス不要、Node.js / Python 実行時依存不要、MCP スキーマによるプロンプト課税ゼロです。

| Hook レイテンシ | ピークコンテキスト（A/B） | ワンショット統合診断（`check`） | 実行時オーバーヘッド |
| :---: | :---: | :---: | :---: |
| **`~2.2 ms`**<br><sub>Python 比 `12×` 高速・Node `SessionStart` 比 `~22×` 高速・未使用 `Stop` = `0 ms`</sub> | **`-44.8%`**<br><sub>`79.9k → 44.2k` tokens・階層クランプ＋セッション重複排除＋`≥120k` 画像ガード</sub> | **`~8–17 ms`**<br><sub>`doctor`+`audit`+`status`+`ledger` を 1 プロセスで実行・`10.3×–13.6×` 高速化</sub> | **`0 依存 / 0 MCP`**<br><sub>単一 `~166 KB` C99 バイナリ・常駐なし・MCP スキーマ税ゼロ</sub> |

---

## クイックインストール

> **対応プラットフォーム**: **macOS / Linux / WSL**（ネイティブ Windows には現在未対応です）。
>
> **ネイティブ高速化**: `npx -y agy-tune install` 実行時に内蔵のゼロ依存 C99 エンジン（`scripts/build-native.sh`）を自動ビルドし、Hook 遅延を Python フォールバック（`~26 ms`）から **`~2.2 ms`（10 倍以上高速）** へ短縮します。C コンパイラがない環境では自動的に `scripts/fallback.py` にフォールバックします。

```bash
npx -y agy-tune install
```

```bash
# インストール直後の確認（~10 ms）
npx -y agy-tune status
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent
```

---

## 実測ベンチマーク（macOS arm64）

| 指標 | ベースライン | `agy-tune`（C99） | 改善 |
| :--- | :--- | :--- | :--- |
| `read_file` ガード（交互 A/B・20 回） | 27.6 ms（Python） | **2.2 ms**（P50） | **12.0× 高速化（-91.7%）** |
| `run_command` 安全ガード（P50） | — | **1.9 ms** | 決定論的ローカル防御 |
| `SessionStart` スナップショット（P50） | 52.9 ms（Node.js Hook） | **2.4 ms**（ゼロ fork C99） | **22.5× 高速化** |
| 4 コマンド統合診断（`check`） | 111.4 ms（`run.py` × 4） | **8.2 ms**（軽量）/ **16.6 ms**（545 セッション実環境） | **10.3×–13.6× 高速化** |
| `audit --since 7d` ウォームキャッシュ | — | **4.0 ms**（P50） | トークン＋レイテンシ二重台帳 |
| `doctor --storage`（ネイティブ C99） | — | **10.9 ms** | ストレージ・ログ肥大化を即座に検出 |
| 未使用時の `Stop` Hook | 4.0 ms/ターン | **0 ms/ターン**（デフォルト無効） | **完全削減** |
| 複数ファイル調査のピークコンテキスト（A/B） | 79.9k tokens | **44.2k tokens** | **-44.8%** |

---

## 直交設計と共存

`agy-tune` は MCP バッチ高速化プラグイン（[`agy-fast`](https://github.com/INK-Q/agy-fast) 等）と役割が直交します。単体でも、併用でも干渉しません。

- **`agy-tune`**：`~2 ms` の実行時ハードガード（階層化 `read_file`・`cmd-guard`・`>=120k` 画像ブロック・`post-compact` 復元）と `~10–17 ms` の全層環境・二重台帳診断を、常駐ゼロ・MCP スキーマ税ゼロで提供します。
- **`agy-fast` 共存時の自動譲歩**：`agy-fast` が有効な環境を自動検知し、`SessionStart` スナップショットを自動抑止します（重複起動バイト **`-99.7%`**、`AGY_TUNE_SNAPSHOT=force` で強制出力も可能）。
- **`rtk` 併用**：`run_command` の出力圧縮を担う [`rtk`](https://github.com/rtk-ai/rtk) と `PreToolUse` で直交共存します。

---

## アーキテクチャ

- **8 モジュール分割の C99 コア（`src/` → 単一 `~166 KB` `bin/agy-tune`）**：`common.c` / `guard_read.c` / `guard_cmd.c` / `session.c` / `diag_doctor.c` / `diag_audit.c` / `ledger.c` / `main.c`。
- **階層化 `read_file` 予算**：範囲指定なしの読み込みは `300L / 12 KiB`（超過時は `<=200L` に自動クランプ）、`StartLine`/`EndLine` 明示のターゲット読み込みは `400L / 18 KiB` まで許可し、余計な `~6–8 s` TTFT ラウンドトリップを防ぎます。
- **統一環境変数 `AGY_TUNE_*`**：旧 `AGY_CONTEXT_GUARD_*` エイリアスも後方互換で維持し、`status` で一覧表示します。

---

## 主なコマンド

```bash
# 1. ワンショット統合診断（~10–17 ms）
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent

# 2. ステータス確認・一時停止/再開・Skill ROI・ストレージ診断・安全クリーンアップ
npx -y agy-tune status
npx -y agy-tune pause && npx -y agy-tune resume
npx -y agy-tune doctor --workspace "$PWD" --skill-roi --days 30
npx -y agy-tune doctor --workspace "$PWD" --storage
npx -y agy-tune doctor --workspace "$PWD" --clean-safe

# 3. オプトイン ACP 自動圧縮（デフォルト無効で Stop 負荷 0 ms）
npx -y agy-tune compact --dry-run
npx -y agy-tune compact --enable   # センチネル + Stop Hook を有効化；--disable で解除
```

---

## 更新履歴

### v1.6.0
- **`read_file` 誤拒否の解消と Antigravity CLI 1.6.4 マルチモーダル対応**：複数行の UTF-8 テキスト（`<=300L`・`>12 KiB`）を minified 誤判定で拒否せずバイト予算内で自動クランプ。範囲指定超過時も `200L` へ急落させず `400L / 18 KiB` で単調クランプ（単一パス化で `+9.0%` 高速化）。`.docx`/`.xlsx`/`.pptx`/`.heic`/`.webm` 等の非テキスト・マルチモーダル指定への `StartLine`/`EndLine` 注入を防止。
- **サブエージェント `SessionStart` 自動譲歩**：`rootConversationId != conversationId` を検知して `{}` を返却（`-99.8%` バイト、`+24.1%` 高速化）。
- **CLI / App デュアルサーフェス対応と `cmd-guard` 誤検知削減**：`transcriptPath` からサーフェスを動的判定し、3 サーフェス全ての `brain/*/scratch` を安全認識。`git tag --sort` 等の読み取りクエリや `rg`/`git commit` 内の SQL 文字列の誤検知を解消。
- **マルチサーフェスストレージ診断**：`doctor --storage --surface cli|app|ide|all` で `conversations/` 容量と `agy conversations compact|clean` 提案を追加、ワークスペース `.agents/hooks.json` も監査（バイナリ増分 `+8 B`）。

### v1.5.1
- **階層化 `read_file` 予算**：無指定読込（`300L / 12 KiB`）と範囲指定読込（`400L / 18 KiB`）を分離し、意図的なスライス読込の過剰分割を解消。
- **モジュール化 C99 コア（`src/`）と軽量化**：2,868 行の単一ファイルを 8 モジュールへ分割（単一 `~166 KB` バイナリ維持）。重複していた `run.py`・`bin/context-guard`・`ssd_audit.py` を削除（非 C スクリプト -45%）。
- **ゼロ fork `SessionStart` 強化と `agy-fast` 自動譲歩**：直近 3 件の commit と `Makefile` ターゲットを `~2.4 ms` で抽出し UTF-8 文字境界で安全に切り詰め。`agy-fast` 有効時は重複スナップショットを自動抑止（`-99.7%`）。
- **二重台帳 `audit` と全層 `doctor`**：`audit` にレイテンシ・ターン帰属台帳を追加。`doctor` に CLI / Desktop 無効化済み MCP キャッシュ検出、共存診断、ネイティブ `--storage`、`--clean-safe` の古い大容量 `task-*.log` 整理を追加。
- **`AGY_TUNE_*` 設定統一**：環境変数とガード理由メッセージを自己説明的に統一（旧エイリアス互換維持）。

## ライセンス

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
