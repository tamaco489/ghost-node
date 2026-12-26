# API の定義の検査のレシピ。
# PR の CI が呼ぶものだけを書く。justfile が読み込む。
# just/local.just と just/verify.just のレシピには依存させない。
# DOC: https://just.systems/man/en/imports.html

# API の定義 (docs/api/*.openapi.yaml) の形式、キーの重複、サーバーの登録との一致を検査する
[group('api')]
api-check:
    scripts/api-check.sh
