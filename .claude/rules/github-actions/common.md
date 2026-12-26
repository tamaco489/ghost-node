---
paths:
  - ".github/workflows/**/*"
  - ".github/actions/**/*"
  - ".github/{actionlint,zizmor}.{yml,yaml}"
---

# GitHub Actions の共通の規約

## 対象

- `.github/workflows/` と `.github/actions/` のすべて
- CI は `.claude/rules/github-actions/ci.md`、CD は `.claude/rules/github-actions/cd.md`、Claude を動かすものは `.claude/rules/github-actions/claude-action.md` も読む

## 特性

- リポジトリは公開で、実行のログと成果物をだれでも見られる。無料の secret scanning はログを見ないので、漏れても気付けない
- フォークからの `pull_request` には secret が渡らず、`GITHUB_TOKEN` は読み取りだけになる

## 守ること

### トリガ

- PR のコードを動かす workflow は `pull_request` だけで書き、secret を使わない
- `pull_request_target` を使わない。外部の人のコードに、secret と書き込みの権限を渡すおそれがある
- `issue_comment` で動く workflow では、だれのコメントかを確かめ、フォークの PR のコードを取得して動かさない

### action の固定

- `uses:` は `actions/checkout@v7.0.1` のように完全なバージョンのタグで書き、`.github/workflows/actions.lock` で固定する。action が内側で使う action も固定される
- lockfile は `gh actions-lock` で作り、手で編集しない。`uses:` を変えたら実行し、一緒にコミットする
- `--accept-moved` は、タグの中身が変わった理由を確かめるまで使わない
- lockfile の対象にならない再利用 workflow は完全な SHA、イメージは `@sha256:` で固定する
- 新しい action を足す前に、`just` のレシピか `run` の 1 行で済まないかを確かめる
- バージョンは、書くときに最新のリリースを確かめる

### 権限と機密情報

- 先頭に `permissions: contents: read` を書く。足りない権限は、使うジョブだけに足す。ジョブに書くと、書かなかった権限は `none` になるので、`contents: read` も書く
- push しないジョブの `actions/checkout` には `persist-credentials: false` を付ける
- secret は、使うステップの `env` か `with` だけに渡す。加工した値は `::add-mask::` で隠す
- `env`、`set -x`、`docker compose config`、`toJSON(secrets)` の結果をログに出さない。成果物は、上げるファイルの名前を挙げる

### 式の埋め込み

- `run` の中に `${{ }}` を書かない。`env` に入れ、`"$NAME"` で使う。PR のタイトルやブランチ名は、外部の人が決められる

  ```yaml
  env:
    TITLE: ${{ github.event.pull_request.title }}
  run: scripts/check-title.sh "$TITLE"
  ```

### 書き方

- ファイル名は `ci-<対象>.yaml`、`cd-<対象>.yaml`、`claude-<すること>.yaml` のどれかにする。規約の `paths` と、`labels.md` の `ci` と `cd` の対象に合わせるため
- ランナーは `ubuntu-26.04` のようにバージョンを書く。`ubuntu-latest` は中身が変わる。self-hosted は公開リポジトリでは使わない
- すべてのジョブに `timeout-minutes` を書く。既定は 360 分
- `defaults.run.shell: bash` を書く。書かないと `pipefail` が付かず、パイプの途中の失敗が消える
- workflow、ジョブ、ステップに `name` を付ける
- 処理は `just <レシピ>` を呼ぶ。分岐と繰り返しは `scripts/` に出す (`.claude/rules/code/justfile.md`)
- 同じリポジトリの action は `uses: $/.github/actions/<名前>` で参照する。`./` は lockfile の対象にならない
- `::set-output` と `::save-state` を使わない。`$GITHUB_OUTPUT` と `$GITHUB_STATE` を使う

## 検証

CI (`ci-lint.yaml`) も同じレシピを動かす。

| 確認すること  | コマンド                  | ファイルの変更 |
| ------------- | ------------------------- | -------------- |
| 構文          | `just workflow-lint`      | なし           |
| 安全性        | `just workflow-audit`     | なし           |
| action の固定 | `just actions-lock-check` | なし           |
| YAML の誤り   | `just yaml-lint`          | なし           |

- `gh actions-lock` は `gh extension install github/gh-actions-lock` で入れる。入れるのはユーザーに確かめてから行う
- actionlint は、`ubuntu-26.04` や `$/` のような新しい書き方を誤って指摘することがある。公式の文書で正しいことを確かめ、`.github/actionlint.yaml` に対象を絞って書く
- 指摘を無視するときは、対象の規則を書き、理由を付ける

## 公式ドキュメント

- [Secure use reference](https://docs.github.com/en/actions/reference/security/secure-use): 権限、トリガ、外から来る値を扱うとき
- [Workflow dependency lockfiles](https://docs.github.com/en/actions/concepts/security/workflow-dependency-lockfiles): action を足す、上げるとき
- [gh-actions-lock](https://github.com/github/gh-actions-lock): lockfile を作り直すとき
- [Workflow syntax](https://docs.github.com/en/actions/reference/workflows-and-actions/workflow-syntax): 書き方を調べるとき
- [zizmor の規則](https://docs.zizmor.sh/audits/): 指摘の意味を調べるとき
