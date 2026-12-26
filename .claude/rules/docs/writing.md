---
paths:
  - "docs/**/*.md"
  - "docs/api/*.openapi.yaml"
  - "**/README*.md"
---

# 文書の規約

## 対象

- `docs/` の文書と README

## 特性

- `docs/` は規約ではなく、現状の説明を持つ。Claude に守らせる決まりは `.claude/rules/` に書く
- リポジトリは公開されていて、だれでも読める

## 守ること

日本語の書き方とファイルの書式は `.claude/rules/common/writing.md` に従う。

### 構成

- README は直下に置かず、`docs/README.md` (英語) と `docs/README.ja.md` (日本語) を入り口にする
- README の章は「このリポジトリについて」「目的」「対象外」「使う技術」の順にし、動くものができたら「使い方」、文書が増えたら「ドキュメント」の索引を足す。最後に「Claude への頼み方」を置く
- README は入り口と索引にする。「使い方」は、必要な道具と `.env` の準備、ビルド、単体テスト、データの投入、起動、停止のコマンドだけにする。エンドポイントは `docs/api/`、起動の詳細と手順は `docs/usage/` に書く
- 文書は `docs/<領域>/<名前>.md` と `<名前>.ja.md` に置く。足したら、両方の README の索引と `CLAUDE.md` の表に足す
- 1 つの文書では 1 つの目的だけを扱い、最初の段落で何の文書かが分かるようにする

### API の定義

- パス、項目、範囲、ステータスコード、エラーの `code` は `docs/api/*.openapi.yaml` に書き、Markdown にエンドポイントの表を作らない。`docs/api/*.md` には、振る舞い、共通のエラー、既定値、呼び出しの例を書く
- 定義は手で書く。値はサーバーのコードを開いて確かめ、API を変えたら同じ PR で直す
- 定義を変えたら `just api-check` で、形式、キーの重複、パスとメソッドがサーバーの登録と一致するかを確かめる。CI も同じレシピを動かす
- 応答の形とステータスコードは、`just test-api` が、起動したサーバーに送って確かめる。変えたエンドポイントだけを `just test-api "POST /v1/rooms"` のように流せる
- 定義の説明は日本語だけで書く。サーバーの動きを型で表せないとき (`min_ms` が `max_ms` より大きいと断るなど) は、説明に書き、`tests/api/hooks.py` の除外にも同じ条件を足す。整数の `1.0` のように、送る値の作り方で避けられるものは、`tests/api/schemathesis.toml` で設定する

### 英語と日本語の組

- 両方を同じ PR で直す。見出し、表の行、コードの数と順番をそろえる
- 先頭に `[English](./<名前>.md) | [日本語](./<名前>.ja.md)` を置く
- 英語版からは英語の文書に、日本語版からは日本語の文書にリンクする

### 事実

- コマンド、パス、ポート、設定の値は、コードか設定のファイルを開いて確かめてから書く
- まだないものを、あるように書かない。予定は Issue に書く
- ツールのバージョンは、固定しているファイルを示す。固定していないものは、動作を確かめたバージョンだと分かるように書く

### 書き方

- 日本語版は「です・ます」で書く
- 題材には触れず、負荷テストの標的にする HTTP サーバーとだけ説明する
- 作業した日付や、Issue と PR の経緯を書かない。今の状態と、その理由だけを書く
- リポジトリの中へのリンクは相対パスにする。コードブロックには言語を付ける
- 機密情報、個人の情報、まだ直していない弱点を書かない

## 検証

リポジトリのルートで、すべて実行する。どれもファイルを変更しない。

````sh
# 書式
npx --yes prettier@3 --check docs

# リポジトリの中へのリンク切れ。何も出なければよい
find docs -name '*.md' | while read -r f; do
  { grep -oE '\]\([^)#: ]+[)#]' "$f" || true; } | sed -E 's/^\]\(//; s/[)#]$//' | while read -r p; do
    [ -e "$(dirname "$f")/$p" ] || echo "NG $f: $p"
  done
done

# 英語と日本語の、見出し、表の行、コード、画像の数。違うものだけが出る
find docs -name '*.ja.md' | while read -r ja; do
  en="${ja%.ja.md}.md"
  for k in '^#' '^|' '^```' '!\['; do
    [ "$(grep -c -- "$k" "$ja")" = "$(grep -c -- "$k" "$en")" ] || echo "NG $ja: $k"
  done
done
````

- 数がそろっていても、値が違うことがある。変えた行の数値と条件を、1 つずつ見比べる
- 外部の URL は `curl -sL -o /dev/null -w '%{http_code}' <URL>` で開けることを確かめる
- 書いたコマンドは、読み取りだけのものは実行して確かめる

## 公式ドキュメント

- [GitHub の Markdown の書き方](https://docs.github.com/en/get-started/writing-on-github/getting-started-with-writing-and-formatting-on-github/basic-writing-and-formatting-syntax): 相対リンクや注意書きを使うとき
- [GitHub の README](https://docs.github.com/en/repositories/managing-your-repositorys-settings-and-features/customizing-your-repository/about-readmes): README の置き場所を変えるとき
