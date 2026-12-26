# C++ のテストのレシピ。
# PR の CI が呼ぶものだけを書く。justfile が読み込む。
# just/local.just と just/verify.just のレシピには依存させない。
# DOC: https://just.systems/man/en/imports.html

# 単体テストを ASan と UBSan 付きで動かす ("auth friend" のように渡すと、それを使うテストだけ)
[group('test')]
test-unit modules="":
    scripts/heavy.sh scripts/toolchain-run.sh scripts/test-labeled.sh asan unit {{ quote(modules) }}

# 単体テストを TSan 付きで動かす (モジュールの渡し方は test-unit と同じ)
[group('test')]
test-unit-tsan modules="":
    scripts/heavy.sh scripts/toolchain-run.sh scripts/test-labeled.sh tsan unit {{ quote(modules) }}

# 使い捨ての PostgreSQL を起動し、DB の結合テストを ASan と UBSan 付きで動かす (モジュールの渡し方は test-unit と同じ)
[group('test')]
test-db modules="":
    scripts/heavy.sh scripts/test-db.sh asan {{ quote(modules) }}
