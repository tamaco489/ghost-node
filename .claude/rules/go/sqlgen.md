---
paths:
  - "tools/sqlgen/**/*"
  - "db/master/**/*"
  - ".golangci.{yml,yaml}"
---

# Go の SQL 生成ツールの規約

## 対象

- DB に入れる SQL のファイルを生成する `tools/sqlgen/` と、もとになる `db/master/` の CSV。マスターと、レイドとギルドの初期値は CSV から、ユーザーは固定のシードの乱数から作る。ユーザーの所持品や履歴は、マスターの CSV にある ID だけを指す
- 生成した SQL の投入は `.claude/rules/db/load.md` も読む

## 特性

- `go.mod` は `tools/sqlgen/` に置く。直下から動かすときは `go -C tools/sqlgen run .` のように書く。`-C` は `go` の直後に置き、相対パスは `tools/sqlgen/` からになる
- `just db-gen` は、コンテナではなく、手元の Go で動く。`.tool-versions` のバージョンの Go が要る
- DB には接続しない。SQL のファイルを書くだけなので、パラメーターは使えない

## パッケージ

直下の `main` は、パスを渡し (`main.go`)、読み込みから書き出しまでをつなぐ (`generate.go`) だけにする。

| `internal/` の下 | 役割                                                                     |
| ---------------- | ------------------------------------------------------------------------ |
| `schema/`        | 表と列の定義、1 行分の型、値の変換、1 つの表の中の検査、主キーの並べ替え |
| `source/`        | CSV の読み込みと解析、表をまたぐ検査                                     |
| `sqlfile/`       | 値の引用、INSERT 文、ファイルの置き換え                                  |
| `random/`        | 固定のシードの乱数                                                       |
| `master/`        | CSV から作るデータ                                                       |
| `user/`          | 乱数から作るユーザーのデータ、乱数の列の番号                             |
| `testutil/`      | 複数のパッケージのテストで使う補助                                       |

- 依存は `main` → `master`、`user` → `source`、`sqlfile`、`random` → `schema` の向きだけにする。同じ段のパッケージどうしは依存させない。`schema` と `random` は、ほかのパッケージに依存しない
- テストのコードだけは、下の段から上の段を使ってよい。`schema` のテストは、`schema_test` パッケージから `source` を使う
- テストの補助以外のコードから、`testutil` を使わない

## 守ること

### 値の書き出し

- 値を SQL にする関数を 1 か所に集め、`fmt.Sprintf("'%s'", v)` のように直接埋め込まない。linter では見つからない
- 文字列を引用する関数は、`'` を `''` にし、NUL と不正な UTF-8 をエラーにする
- 数、日時、真偽値は、Go の型に直してから書き出す
- 表と列の名前は、Go の定数だけから取る

### 同じ入力から同じ出力

- `map` を回した順に出力しない。主キーで並べる
- `time.Now()` を呼ばない
- 乱数は `math/rand/v2` の `rand.New(rand.NewPCG(...))` だけを使う。パッケージ直下の関数と、古い `math/rand` は使わない
- 乱数の列は、値を決める項目ごとに分け、番号は `user/streams.go` に書く。項目を足すときは新しい番号を使い、今ある番号を変えたり、使い回したりしない。ほかの項目の値が変わるため
- 分布と割合は整数で計算する。浮動小数点の `x*y + z` は CPU で値が変わりうるので、手元と CI で出力が食い違う

### CSV の検査

`encoding/csv` がエラーにしないものを、自分で確かめる。

- ヘッダーの名前と順番を、定数と照合する
- BOM、NUL、不正な UTF-8 はエラーにする。`TrimSpace` で黙って直さない
- 空欄と `""` は区別できない。空欄を `NULL` とするかエラーとするかを、列ごとに決めて書く
- 外部キーがないので、参照先の行があるかを、生成の前に確かめる
- 整数は `strconv.ParseInt` に列のビット数を渡す。`ParseFloat` は `NaN` と `Inf` を通すので使わない
- 日時は、オフセット付きの RFC 3339 だけを受け付け、UTC で出す
- 誤りは `ファイル:行:列名` を付け、`errors.Join` でまとめて返す。行番号は `FieldPos` から取る。1 つでも誤りがあれば、何も出力しない

### ファイルの書き出し

- 所持品や履歴のように行の多い表は、行をスライスにためず、主キーの順に 1 行ずつ作って書く。並べ替えが要るもの (フレンドの関係など) は例外
- 同じディレクトリの一時ファイルに書き、`Flush`、`Close`、`os.Rename` の順で置き換える。すべてのエラーを確かめ、失敗したら一時ファイルを消す。途中で切れた SQL も、文の切れ目なら投入できてしまうため

### 書き方

- エラーは `fmt.Errorf("...: %w", err)` で包む。エラーを返すときは、ほかの戻り値に値を入れない
- 失敗する場合を先に返し、`else` を使わない。値を対応させるだけの分岐は `map` にする
- 1 つのファイルには 1 つの役割だけを置き、テストのファイルも同じ分け方にする
- `os.Exit` と `log.Fatal` は `main` だけで使う。どちらも `defer` を動かさない
- 標準ライブラリだけで書く。goroutine と外部のモジュールは使わない。必要になったら、理由を PR に書く

### バージョンと道具

- Go のバージョンは、`go.mod` と `.tool-versions` の両方に同じものを書く。`go mod init` は 1 つ前のバージョンを書くことがある
- golangci-lint は、標準の linter に `errorlint` と `modernize`、formatter の `gofmt` と `goimports` を足す
- `exclusions.presets` の `std-error-handling` を使わない。`Flush` と `Close` の指摘が消える

### テスト

- テーブル駆動テストは `map[string]struct{...}` で書き、キーを日本語のケース名にする
- テスト用の CSV は `tools/sqlgen/testdata/master/` に、ゴールデンファイルは、比べるパッケージの `testdata/` に置く
- 出力はゴールデンファイルと比べる。`'`、`\`、改行、`:name`、日本語、空欄を含める
- ゴールデンファイルの更新は、`tools/sqlgen/` で `go test ./internal/master ./internal/user -update` を動かす。`./...` は、`-update` のないパッケージで失敗する
- 引用の関数には Fuzz のテストを書く

## 検証

リポジトリの直下で、すべて実行する。CI (`ci-go.yaml`) も同じレシピを動かす。

| 確認すること               | コマンド            | ファイルの変更                   |
| -------------------------- | ------------------- | -------------------------------- |
| 書式と lint                | `just go-lint`      | なし                             |
| テスト                     | `just go-test`      | なし                             |
| 依存の過不足               | `just go-mod-check` | なし                             |
| CSV の誤りと、出力の再現性 | `just db-gen-check` | `db/generated/` (コミットしない) |

## 公式ドキュメント

- [encoding/csv](https://pkg.go.dev/encoding/csv): 読み取りの決まりを変えるとき
- [math/rand/v2 の紹介](https://go.dev/blog/randv2): 乱数を使うとき
- [浮動小数点の演算](https://go.dev/ref/spec#Floating_point_operators): 計算を足すとき
- [PostgreSQL の字句の構造](https://www.postgresql.org/docs/18/sql-syntax-lexical.html): 引用の関数を変えるとき
- [golangci-lint の除外](https://golangci-lint.run/docs/linters/false-positives/): 指摘を抑えるとき
