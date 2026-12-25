# 手元だけで使う、検証用のレシピ。justfile が読み込む。
# ここだけを変えた PR では、CI の重いジョブが動かない。CI が呼ぶレシピは justfile に書く
# DOC: https://just.systems/man/en/imports.html

# サーバーをビルドして起動し、管理 API で設定した遅延が外から測っても設定どおりに出るかを確かめる (先に just db-load all でデータを入れておく。5 分から 8 分かかり、測る間はほかの重い処理を動かさない)
verify-latency:
    scripts/heavy.sh just _verify-latency

# verify-latency の中身。起動と測定の間にほかの処理が入ると、別のサーバーを測るので、1 つのロックで包む
_verify-latency: _server-up
    scripts/verify-latency.sh

# サーバーをビルドして起動し、接続の使い回し、切断、上限、期限の動きと /metrics の接続の数を確かめる (先に just db-load all でデータを入れておく。2 分半ほどかかり、その間はほかの重い処理を動かさず、負荷用のポートにつながない)
verify-connections:
    scripts/heavy.sh just _verify-connections

# verify-connections の中身。起動と確認の間にほかの処理が入ると、別のサーバーを確かめるので、1 つのロックで包む
_verify-connections: _server-up
    scripts/verify-connections.sh

# サーバーをビルドして起動し、/metrics の件数、時間、注入した失敗の数が、送ったリクエストと一致するかを確かめる (先に just db-load all でデータを入れておく。起動のあと 2 分ほどかかり、測る間はほかの重い処理を動かさない)
verify-metrics:
    scripts/heavy.sh scripts/verify-metrics.sh

# サーバーをビルドして起動し、oha で測った百分位と待ち時間の数え落としが、計算した期待値と合うかを確かめる (先に just db-load all でデータを入れておく。起動のあと 7 分ほどかかり、測る間はほかの重い処理を動かさない)
verify-expected-values:
    scripts/heavy.sh scripts/verify-expected-values.sh
