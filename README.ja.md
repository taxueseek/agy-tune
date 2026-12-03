# agy-tune

[English](README.md) | [中文](README.zh.md) | **日本語**

**Google Antigravity（`agy` CLI・デスクトップアプリ）向けの省トークン・高速化・ガードフック・環境診断プラグイン**

*コンテキスト肥大化を防ぎ、`read_file` ガードフックを約 4.5〜7 ms で高速動作（再起動不要の一時停止・状態確認対応）、デスクトップ版のクラウド審査遅延を回避し、Antigravity 環境をオフライン診断します。外部依存ゼロ。*

---

## 仕組み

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

1. **コンテキスト肥大化防止ルール（`rules/AGENTS.md`）**: 先に該当箇所を特定してから 150〜200 行単位で読み込みます。CLI では `rg -n`、Antigravity デスクトップ版では組み込み許可リスト（`grep -rn`、`git ls-files` + `|`）を優先し、2〜3 秒のクラウド審査待ちを回避します。
2. **ミリ秒級ガードフック（`PreToolUse` + `SessionStart`）**: 1 回の `read_file` を 250 行・32 KB で制限し、デフォルトの `overwrite` 自動クランプで 200 行に収めて即許可（リトライ 1 ターンを節約）。非ブロッキング `flock` による 60 秒間の重複読み込み抑止、長文コンテキスト時の画像読み込み遮断、`<0.05 ms` の再起動不要 `pause` センチネル、256 KB ローテーションログを備えます。
3. **オフライン環境診断・トレンド監査（`doctor.py` + `audit_context_bloat.py`）**: 無効化設定でも起動し続けるゾンビ MCP プロセス、静的プレフィックスのトークン肥大化、重複スキル、過去セッションのコンテキスト推移を可視化します。

---

## 実測ベンチマーク

macOS (arm64) + `agy 1.5.14` での同一タスク A/B 比較結果（詳細は [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)）：

| 指標 | 導入前 | 導入後 | 変化 |
| :--- | :--- | :--- | :--- |
| 広範囲・複数ファイル調査時のピークコンテキスト | 79.9k tokens | **44.2k tokens** | **-44.8%** |
| 新規入力トークン / キャッシュ読み込みトークン | 82.0k / 277.0k | **44.2k / 102.8k** | **-46.1% / -62.9%** |
| 50 KB 単一行 minified ファイル時のフック遅延（20 回中央値） | 288.1 ms (Python) | **7.2 ms (Native C)** | **-97.5%（39.8 倍高速化）** |
| `run-guard.sh` ゼロフォーク通過遅延（中央値 / p95） | 9.39 ms / 15.46 ms | **4.55 ms / 5.04 ms** | **-51.5% / -67.4%** |
| セッションあたりのゾンビ MCP サブプロセス数 | 1 / session | **0** | **ゼロ化** |

---

## 1 分インストール

### 方法 1: npm / npx でワンコマンド導入（推奨）

フルプラグイン（`rules`・`PreToolUse` / `SessionStart` フック・診断スキル）の導入、ネイティブ C99 ガードのコンパイル、有効化を一括で行います。

```bash
npx -y agy-tune install
```

### 方法 2: Antigravity に直接インストールを依頼

Antigravity のチャットに次を送信するだけです：

```text
npx -y agy-tune install を実行して Antigravity プラグイン agy-tune を導入し、完了後に status と doctor を実行してネイティブ C ガードが有効であることを確認してください。
```

### 方法 3: `agy plugin install` を使う

```bash
agy plugin install https://github.com/taxueseek/agy-tune
# 任意: 約 0.2 秒でネイティブ C99 バイナリをビルド（未ビルド時は Python 3 標準ライブラリで自動フォールバック）
~/.gemini/config/plugins/agy-tune/scripts/build-native.sh
```

### 方法 4: `skills.sh` から診断スキルだけ試す

```bash
npx skills add taxueseek/agy-tune
```

> 補足: `skills.sh` 単独導入時は診断・制御スキルのみ有効になります。`PreToolUse` ガードフックと `rules/AGENTS.md` まで有効にするには `npx -y agy-tune install` を実行してください。

---

## 日常の操作と診断

```bash
# 1. ガードの動作モード（Native C / Python）、一時停止状態、直近のクランプ・拒否履歴を確認
npx -y agy-tune status

# 2. セッションを再起動せずに read_file ガードを一時停止・再開
npx -y agy-tune pause
npx -y agy-tune resume

# 3. 環境診断と実測下限ヘッドルーム（ゾンビ MCP、静的プレフィックス量、重複スキル、フック状態）
npx -y agy-tune doctor --workspace "$PWD"

# 4. 過去セッションのコンテキスト肥大化・キャッシュヒット率・推移を監査
npx -y agy-tune audit --since 2026-11-01

# 5. 正当性ゲート付きインターリーブ A/B ベンチマーク（ローカルガード / エンドツーエンド `agy -p`）
npx -y agy-tune bench guard --samples 7
npx -y agy-tune bench agy --samples 3 --control-args "--effort low" --candidate-args "--effort medium"

# 6. チューニング実験台帳の記録・参照・プラトー検知
npx -y agy-tune ledger show
npx -y agy-tune ledger add --lever "trim-heavy-desc" --verdict keep --delta-tokens -420 --reason "4 件の冗長な SKILL.md 説明を圧縮"
```

---

## 環境変数

| 変数 | デフォルト | 説明 |
| :--- | :--- | :--- |
| `AGY_CONTEXT_GUARD_MAX_LINES` | `250` | 1 回の `read_file` で許可する最大行数 / スライス幅 |
| `AGY_CONTEXT_GUARD_MAX_BYTES` | `32768` | 1 回の `read_file` で許可する最大バイト数（単一行 minified ファイルにも対応） |
| `AGY_CONTEXT_GUARD_DEDUP_SEC` | `60` | 同一セッション内で未変更ファイルの重複読み込みを抑止する秒数（`0` で無効） |
| `AGY_CONTEXT_GUARD_IMAGE_KB` | `400` | 長文セッション時の画像読み込み遮断しきい値（`transcript.jsonl` の KB、`0` で無効） |
| `AGY_CONTEXT_GUARD_MODE` | `clamp` | 上限超過時の動作：`clamp`（デフォルト、200 行へ自動クランプして即許可）または `deny`（拒否） |
| `AGY_CONTEXT_GUARD_OUTLINE` | `0` | オプションのスローパス拡張（`1` で有効化）：大きなソースコードの拒否時にローカル `ast-grep`（>= 0.51）があれば、`<=1600 B` のシンボル行番号一覧を 200 ms 上限で拒否理由へ直接埋め込み（未導入時は自動フォールバック） |
| `AGY_CONTEXT_GUARD_DATA_DIR` | `PLUGIN_DATA` | `paused` センチネル・重複キャッシュ・`events.jsonl`・`tuning-ledger.jsonl` の保存先を上書き（既定: `PLUGIN_DATA` → `$AGY_HOME/antigravity-cli/plugin_data/agy-tune` → `$TMPDIR/agy-tune-data-<uid>`） |
| `AGY_TUNE_LEDGER_FILE` | `<DATA_DIR>/tuning-ledger.jsonl` | チューニング実験台帳 JSONL の明示パス |
| `AGY_SESSION_START_DISABLED` | `0` | `1` を設定すると `SessionStart` ワークスペーススナップショット注入を無効化 |
| `AGY_HOME` | `~/.gemini` | `doctor.py` / `audit_context_bloat.py` の診断ルートディレクトリを上書き |

---

## 推奨 3 層スタック（任意）

| 層 | ツール | 役割と導入 |
| :--- | :--- | :--- |
| **上流: ローカル高速検索** | [`argo-search`](https://github.com/taxueseek/argo)（`local-seek` 内蔵） | `--outline` で構造抽出、`--dot` で隠しディレクトリ探索、`--count` で事前件数確認。導入: `npx -y argo-search` |
| **中流: 読み込みガード・環境診断** | **`agy-tune`**（本プラグイン） | `read_file` 250 行・32 KB ガード（約 4.5 ms）、一時停止制御、省トークンルール、環境診断。導入: `npx -y agy-tune install` |
| **サイドカー: ターミナル出力圧縮** | [`rtk`](https://github.com/rtk-ai/rtk) | `run_command` の冗長な出力を圧縮。対象ツールが重複せず競合なし。 |

---

## 対応範囲とプライバシー

- **検証済み環境**: macOS (arm64) で C/Python 一致テスト、最小 `PATH=/usr/bin:/bin` スモークテスト（`scripts/smoke.sh`）、実セッション動作を検証済み。Linux は POSIX Shell + `flock` で互換。Windows は POSIX `run-guard.sh` / `flock` に未対応。
- **プライバシー**: 完全ローカル・オフライン動作（外部通信ゼロ・追加 LLM 呼び出しゼロ）。`events.jsonl` には時刻・アクション・ファイル basename・行範囲のみを記録し、ファイル本文は一切保存しません（256 KB で自動ローテーション）。

---

## アンインストール

```bash
npx -y agy-tune uninstall
# または agy コマンドで削除
agy plugin disable agy-tune && agy plugin uninstall agy-tune
```

---

## License

[MIT](LICENSE) © 2026 [taxueseek](https://github.com/taxueseek)
