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

# 使い捨ての PostgreSQL とサーバーを起動し、シードと時刻を固定して同じ順に送ると、抽選の結果が同じになるかを確かめる (手元の Go も使う)
verify-same-seed:
    scripts/heavy.sh scripts/verify-same-seed.sh
