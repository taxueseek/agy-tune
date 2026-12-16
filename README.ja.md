# agy-tune

[English](README.md) | [中文](README.zh.md) | **日本語**

**Google Antigravity（`agy` CLI・Desktop）向けの統合ネイティブ C99（~2 ms）高速化・トークン節約・安全ガード・環境診断プラグイン。**

*コンテキスト肥大化を防ぎ、`read_file` / `run_command` を ~2 ms で保護し、環境診断からセッション監査までを ~8 ms で完結します（外部依存ゼロ）。*

---

## v1.4.0 の主な改善

- **単一ネイティブ C99 エンジン化（`bin/agy-tune`）**：`doctor`、`ledger`、および 1 コマンド統合診断 `check`（`doctor` + `audit` + `status` + `ledger`）を C99 に統合。4 コマンド診断フローを **111.4 ms -> 8.2 ms（13.6 倍高速化）** に短縮。
- **スクリプト層を 65% 削減**：重複していた 7 本の Python/Shell ミラースクリプトを削除し、130 行の `scripts/fallback.py` とゼロ fork エントリ `skills/agy-tune/scripts/run.sh` に集約。
- **`SessionStart` の protojson 契約修正**：Antigravity 準拠の `{"injectSteps":[{"systemMessage":{"systemMessage":"..."}}]}` を出力するように修正し、コールドスタート時のワークスペーススナップショット注入を有効化。
- **アイドル Hook のゼロオーバーヘッド化**：`hooks.json` を 1 つの `agy-tune` グループに統合。`Stop` 自動圧縮はデフォルト無効（**0 ms/ターン**、`compact --enable` で有効化）。`post-compact` は stdin の `transcriptPath` を優先し、`stat` サイズ短絡により通常ターンの 64 KB 読み込みを廃止。
- **ホットパス最適化**：`read_file` の単一パス走査（clamp 時の二重 open 廃止）、固定長バイナリ重複排除キャッシュ（`read-cache-<uid>.bin`）、`doctor` へのゴーストプラグイン・重複 `run_command` Hook 検知を追加。

---

## 実測ベンチマーク（macOS arm64）

| 指標 | 改善前 | 改善後（v1.4.0） | 変化 |
| :--- | :--- | :--- | :--- |
| 4 コマンド診断フロー（`doctor`+`audit`+`status`+`ledger`） | 111.4 ms（`run.py`） | **8.2 ms**（直実行） / **10.9 ms**（`run.sh`） | **10.3x–13.6x 高速化** |
| 環境診断（`doctor --workspace`） | 35.1 ms（Python） | **8.6 ms**（`run.sh`） | **4.1x 高速化** |
| ステータス確認（`status`） | 15.6 ms（`run.py`） / 35.3 ms（`cli.js`） | **2.5 ms**（直実行） / **5.7 ms**（`run.sh`） | **2.7x–14.0x 高速化** |
| `read_file` ガード（交互 A/B、20 回） | 27.6 ms（Python） | **2.3 ms**（C99） | **12.0x 高速化（-91.7%）** |
| 未使用時の `Stop` Hook | 4.0 ms/ターン | **0 ms/ターン**（デフォルト無効） | **完全削減** |
| 複数ファイル調査のピークコンテキスト | 79.9k tokens | **44.2k tokens** | **-44.8%** |
| 非 C スクリプト・テスト行数 | 2,942 行 | **1,024 行** | **-65.2%** |

---

## クイックインストール

> **対応プラットフォーム**: **macOS / Linux / WSL**（ネイティブ Windows には現在未対応です）。
>
> **インストール後の高速化**: 内蔵のゼロ依存 C99 エンジン（`scripts/build-native.sh`、`npx -y agy-tune install` で自動ビルド）をコンパイルすることで、Hook レイテンシが Python フォールバックの `~26 ms` から **`~2.2 ms`（10 倍以上高速）** に短縮されます。

```bash
npx -y agy-tune install
```

## 主なコマンド

```bash
# 1. ワンショット統合診断（~8-11 ms）
sh ~/.gemini/config/plugins/agy-tune/skills/agy-tune/scripts/run.sh check --workspace "$PWD" --since 7d --agent

# 2. ステータス確認・一時停止/再開・ログの安全クリーンアップ
npx -y agy-tune status
npx -y agy-tune pause && npx -y agy-tune resume
npx -y agy-tune doctor --workspace "$PWD" --clean-safe

# 3. オプトイン ACP 自動圧縮の有効化・無効化
npx -y agy-tune compact --dry-run
npx -y agy-tune compact --enable   # センチネル + Stop Hook を有効化（環境変数不要）；--disable で解除
```

## ライセンス

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
