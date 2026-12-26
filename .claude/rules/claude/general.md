---
paths:
  - "CLAUDE.md"
  - ".mcp.json"
  - ".claude/settings*.json"
  - ".claude/gh-flow.json"
  - ".claude/hooks/**"
---

# Claude Code の設定の規約

## 対象

- `CLAUDE.md`、`.claude/settings.json`、`.claude/hooks/`、`.mcp.json`
- 規約は `.claude/rules/claude/rules.md`、エージェントは `.claude/rules/claude/agents.md`、スキルは `.claude/rules/claude/skills.md` に従う

## 特性

- `CLAUDE.md` は、すべての会話と自作のエージェントに毎回読み込まれる。`Explore` と `Plan` には届かない
- 規則は `deny`、`ask`、`allow` の順に調べ、最初に当てはまったものが効く。`allow` で `deny` の例外は作れない
- `deny` はコマンドの文字の並びを見る。書き方を変えると通るので、うっかりを防ぐもので、安全の境界ではない
- フックは、サブエージェントの中でも動く。終了コード 2 は「止める」、ほかの 0 以外と時間切れは「記録して続ける」になる

## 守ること

### CLAUDE.md

- 200 行以内にする。書くのは、概要、前提、規約と文書の場所、禁止事項、GitHub の運用だけにする
- 領域の決まりは規約に書き、`CLAUDE.md` には表で場所だけを示す。`@` で規約を読み込まない。`paths` に関係なく毎回読み込まれる
- 決まっていない技術を書かない。決まったら「前提」の表に足す
- 規約や `docs/` の文書を足す、名前を変える、消すときは、表も一緒に直す
- 禁止事項は、`deny` やフックで止めていても残す

### 権限

- `allow` は、よく使い、元に戻せるコマンドだけにする。`Bash(git push:*)` や `Bash(gh api *)` のように、消す操作や外を変える操作まで含む許可を足さない
- `deny` を足すときは、止めたい書き方と通したい書き方の両方を試す
- 編集の拒否は `Edit(<パス>)` で書く。`Write(<パス>)` は照合されない
- `deny` とフックを消したり緩めたりする変更は、ユーザーが求めたときだけ行う

### フック

- 対象を絞り、メインの作業を巻き込んで止めない
- 必ず止めたいフックは終了コード 2 で止め、`"onFailure": "block"` を付ける。付けないと、フック自身が失敗したときに通る。`reviewer-readonly.py` は、うっかりを防ぐものなので付けない
- `timeout` を付け、すぐに終わる処理だけにする
- 場所は `${CLAUDE_PROJECT_DIR}` から書く
- 試験を `.claude/hooks/` に一緒に置き、止める例と通す例の両方を入れる

### 個人の設定と機密情報

- 個人の環境だけの設定は `.claude/settings.local.json` に置く。中身を開かない、表示しない、コミットしない
- トークンを直接書かない。`.mcp.json` では `${変数名}` で環境変数から渡す

## 検証

| 確認すること       | コマンド                                         | ファイルの変更 |
| ------------------ | ------------------------------------------------ | -------------- |
| JSON の構文        | `jq empty .claude/settings.json`                 | なし           |
| フックの試験       | `just hooks-test`                                | なし           |
| `CLAUDE.md` の行数 | `wc -l CLAUDE.md`                                | なし           |
| 書式               | `npx --yes prettier@3 --check CLAUDE.md .claude` | なし           |

- フックの試験は、CI (`ci-lint.yaml`) も同じレシピで動かす
- 権限とフックを変えたら、リポジトリの外の使い捨てのリポジトリで、止めたいコマンドと通したいコマンドを試す。消すコマンドや push そのものは動かさない

## 公式ドキュメント

- [設定](https://code.claude.com/docs/en/settings): `settings.json` を変えるとき
- [権限](https://code.claude.com/docs/en/permissions): `allow` と `deny` を変えるとき
- [フック](https://code.claude.com/docs/en/hooks): フックを変えるとき
- [メモリと規約](https://code.claude.com/docs/en/memory): `CLAUDE.md` を変えるとき
