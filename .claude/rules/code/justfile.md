# justfile の書き方

- レシピの中身は、1 つのコマンドを呼ぶだけにする
- 条件分岐、ループ、引数の検査を含む処理は `scripts/<名前>.sh` に切り出し、レシピはそれを呼ぶだけにする。shebang のレシピと `[script]` のレシピは使わない
  - シェルのファイルなら、エディターと shellcheck でそのまま検査できるため
- レシピの引数をコマンドに渡すときは `{{ quote(name) }}` のように `quote()` で囲む。囲まないと、引数の中の `;` より後ろがコマンドとして実行される
- レシピの直前に、何をするかを 1 行のコメントで書く (`just` の一覧に表示される)

## シェルのファイルの書き方

- 先頭に、何をするか、どのレシピから呼ぶか、使い方 (`# 使い方: scripts/<名前>.sh <引数> ...`) を書く
- `set -euo pipefail` を付け、引数の数を確かめてから使う
- 実行の権限 (`chmod +x`) を付けてコミットする
- 失敗を見落とす書き方をしない
  - `local x` と `x=$(command)` を分ける。1 行で書くと、コマンドの終了コードが消える
  - 途中で失敗しうる関数を、`if` や `||` の条件で呼ばない。関数の中の `set -e` が効かなくなる
- 空かもしれない配列を、そのまま `"${arr[@]}"` で展開しない。macOS の `/bin/bash` (3.2) では、`set -u` のもとで止まる
- shellcheck の指摘をすべて直してからコミットする

## 公式ドキュメント

- [Just Programmer's Manual](https://just.systems/man/en/): レシピの書き方と `quote()`
- [ShellCheck の SC2155](https://www.shellcheck.net/wiki/SC2155): 宣言と代入を分ける理由
- [ShellCheck の SC2310](https://www.shellcheck.net/wiki/SC2310): 条件の中で `set -e` が効かない理由
