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

# サーバーをビルドして起動し、1 つの行を取り合う API に同時に送ると、遅延が順番待ちで積み上がるかを確かめる (先に just db-load all でデータを入れておく。13 分ほどかかり、測る間はほかの重い処理を動かさない。限定アイテムの予約、購入、在庫、価格、販売期間、ランキングのスコア、レイドの HP と攻撃、討伐の記録、時刻、乱数、遅延、障害の設定は、初期状態に戻る)
verify-contention:
    scripts/heavy.sh just _verify-contention

# verify-contention の中身。verify-latency と同じ理由で、1 つのロックで包む
_verify-contention: _server-up
    scripts/verify-contention.sh
