# justfile の書き方

- レシピの中身は、1 つのコマンドを呼ぶだけにする
- 条件分岐、ループ、引数の検査を含む処理は `scripts/<名前>.sh` に切り出し、レシピはそれを呼ぶだけにする。shebang のレシピと `[script]` のレシピは使わない
  - シェルのファイルなら、エディターと shellcheck でそのまま検査できるため
- レシピの引数をコマンドに渡すときは `{{ quote(name) }}` のように `quote()` で囲む。囲まないと、引数の中の `;` より後ろがコマンドとして実行される
- 重い処理 (`.claude/rules/common/working.md` の「手元で重い検証を流すとき」) のレシピやスクリプトを足すときは、レシピから `scripts/heavy.sh` を通して呼ぶ。続けて動かす重い処理は、依存に分けず、まとめて 1 つのロックで包む。分けると、間にほかの処理が入る
- レシピは `just/` の下のファイルに書き、`justfile` が `import` で読み込む。`justfile` に書くのは、`import` の一覧、設定、`default`、`up`、`down` だけにする
  - `mod` は使わない。呼び方が `just db up` に変わり、動く場所もファイルのあるディレクトリになるため
  - `import` は、`justfile` にだけ、1 行に 1 つずつ書く
- レシピを書くファイルは、PR の CI が呼ぶかで分ける。領域のファイルを変えると CI のすべてのジョブが動き、ほかの 2 つでは C++ と Go のジョブが動かない
  - `just/<領域>.just`: PR の CI が呼ぶもの。領域は `cpp`、`test`、`go`、`api`、`lint`、`db`、`server`
  - `just/verify.just`: 検証用のもの (`verify-*`)。手動でだけ動く workflow が呼ぶものも、ここに置く
  - `just/local.just`: 残りすべて。手元だけで使うものと、`main` への push で動く CI だけが呼ぶもの
- 手元だけで使っていたレシピを PR の CI から呼ぶときは、領域のファイルに移す。領域のファイルのレシピは、`just/local.just`、`just/verify.just`、`justfile` のレシピに依存させず、本体からも `just <名前>` で呼ばない
- `default`、`up`、`down` を PR の CI から呼ばない。`up` と `down` は `just/local.just` のレシピに依存するため
- `set` と `export` は `justfile` にだけ書く。読み込んだファイルに書いても、すべてのレシピに効くため
- `just/` にファイルを足すか、名前を変えるときは、`justfile` の `import`、`scripts/ci-lib.sh` の `is_ci_runner`、`scripts/ci-changes-test.sh` の期待の表も直す。`is_ci_runner` にないファイルの変更では、すべてのテストが動く
- レシピを置く場所と依存、設定、`import` の決まりは、`just ci-changes-test` が確かめる
- レシピには `[group('<領域>')]` を付ける。`just` の一覧で、領域の見出しの下に表示される。領域は、置くファイルではなく、レシピの内容で選ぶ (`just/local.just` の `build` は `cpp`)。`default` と、名前が `_` で始まるレシピには付けない
- レシピの直前 (属性があれば、その前) に、何をするかを 1 行のコメントで書く (`just` の一覧に表示される)

## シェルのファイルの書き方

- 先頭に、何をするか、どのレシピから呼ぶか、使い方 (`# 使い方: scripts/<名前>.sh <引数> ...`) を書く
- `set -euo pipefail` を付け、引数の数を確かめてから使う。足りなければ、使い方を出して 1 で終わる
- 値はレシピから引数で渡し、中で動かしたコマンドの終了コードをそのまま返す
- 実行の権限 (`chmod +x`) を付けてコミットする
- 失敗を見落とす書き方をしない
  - `local x` と `x=$(command)` を分ける。1 行で書くと、コマンドの終了コードが消える
  - 途中で失敗しうる関数を、`if` や `||` の条件で呼ばない。関数の中の `set -e` が効かなくなる
- `else` と `elif` を使わない。正しくない場合を先に片付け、本来の流れを一番浅い所に置く。置き換え方は、次の順に選ぶ
  1. 先に `return`、`continue`、`exit` する `if`
  2. 値を決める所を関数に切り出し、その中で先に返す。途中で失敗しうる関数は、`$(関数)` で受けず、結果を変数に入れる。`$( )` の中では `set -e` が効かず、途中の失敗が消えるため
  3. 独立した `if` を並べる。条件が重ならず、前の `if` の中で、あとの条件に使う値が変わらないときだけ。変わると、両方が動く
  4. 取りうる値が決まっているなら `case`
- この決まりは、シェルの文だけに当てはめる。シェルから渡す jq の式や SQL の `CASE` などは、値を選ぶ式で、先に返す形がないので、`else` を使ってよい
- 空かもしれない配列を、そのまま `"${arr[@]}"` で展開しない。macOS の `/bin/bash` (3.2) では、`set -u` のもとで止まる
- `just shell-lint` の指摘をすべて直してからコミットする。CI (`ci-lint.yaml`) も同じレシピを動かす
- レシピやスクリプトを足すときと、CI で動くものが読むファイルを変えるときは、`scripts/ci-changes.sh` の一覧を見直す

## 公式ドキュメント

- [Just Programmer's Manual](https://just.systems/man/en/): レシピの書き方と `quote()`
- [Imports](https://just.systems/man/en/imports.html): レシピのファイルを分けるとき
- [Groups](https://just.systems/man/en/groups.html): 一覧の見出しを変えるとき
- [ShellCheck の SC2155](https://www.shellcheck.net/wiki/SC2155): 宣言と代入を分ける理由
- [ShellCheck の SC2310](https://www.shellcheck.net/wiki/SC2310): 条件の中で `set -e` が効かない理由
