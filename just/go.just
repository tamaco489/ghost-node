# Go の検査とテストのレシピ。
# PR の CI が呼ぶものだけを書く。justfile が読み込む。
# just/local.just と just/verify.just のレシピには依存させない。
# DOC: https://just.systems/man/en/imports.html

# Go のコードの書式と lint を検査する
[group('go')]
[working-directory('tools/sqlgen')]
go-lint:
    golangci-lint run

# Go のテストを動かす (db/schema/ だけの変更ではキャッシュが無効にならないので、毎回動かす)
[group('go')]
go-test:
    scripts/heavy.sh go -C tools/sqlgen test -count=1 ./...

# go.mod と go.sum の依存に過不足がないかを確かめる
[group('go')]
go-mod-check:
    go -C tools/sqlgen mod tidy -diff
