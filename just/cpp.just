# C++ の書式と静的解析のレシピ。
# PR の CI が呼ぶものだけを書く。justfile が読み込む。
# just/local.just と just/verify.just のレシピには依存させない。
# DOC: https://just.systems/man/en/imports.html

# C++ のコードが整形済みかを確かめる
[group('cpp')]
fmt-check:
    scripts/toolchain-run.sh scripts/format.sh check

# PR で変えた .cpp と、変えたヘッダーのモジュールの .cpp を静的解析する (判定できないときは、すべて。"1/3" のように渡すと、3 つに分けた 1 つ目だけ)
[group('cpp')]
tidy-pr shard="":
    scripts/heavy.sh scripts/ci-tidy.sh {{ quote(shard) }}

# 範囲 for の寿命の検査が、誤りの形だけを見つけ、失敗にすべき場合に失敗するかを確かめる (.clang-tidy、scripts/tidy-*.sh、clang のバージョンを変えたときに動かす)
[group('cpp')]
verify-range-for:
    scripts/heavy.sh scripts/toolchain-run.sh scripts/verify-range-for.sh
