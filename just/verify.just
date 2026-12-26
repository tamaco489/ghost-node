# 検証用のレシピ。justfile が読み込む。
# 手元と、手動で動かす workflow (ci-same-seed.yaml) が使う。
# ここだけを変えた PR では、CI の重いジョブが動かない。
# PR の CI が呼ぶレシピは、just/ の領域のファイルに書く。
# main の CI だけが呼ぶレシピは、just/local.just に書く。
# DOC: https://just.systems/man/en/imports.html

# サーバーをビルドして起動し、管理 API で設定した遅延が外から測っても設定どおりに出るかを確かめる (先に just db-load all でデータを入れておく。5 分から 8 分かかり、測る間はほかの重い処理を動かさない)
[group('verify')]
verify-latency:
    scripts/heavy.sh just _verify-latency

# verify-latency の中身。起動と測定の間にほかの処理が入ると、別のサーバーを測るので、1 つのロックで包む
_verify-latency: _server-up
    scripts/verify-latency.sh

# サーバーをビルドして起動し、ランキングの上位の一覧の遅延が、速い応答と遅い応答の二山に分かれるかを確かめる (先に just db-load all でデータを入れておく。3 分半ほどかかり、測る間はほかの重い処理を動かさない)
[group('verify')]
verify-ranking-latency:
    scripts/heavy.sh just _verify-ranking-latency

# verify-ranking-latency の中身。1 つのロックで包む理由は _verify-latency と同じ
_verify-ranking-latency: _server-up
    scripts/verify-ranking-latency.sh

# 使い捨ての PostgreSQL とサーバーを起動し、管理 API で設定した失敗とタイムアウトの率と回数が設定どおりに出るかを確かめる (手元の Go も使う。動いているサーバーと DB は変えない)
[group('verify')]
verify-fault-rate:
    scripts/heavy.sh scripts/verify-fault-rate.sh

# 使い捨ての PostgreSQL で、投入を繰り返しても同じ状態になり、失敗したら元のまま残るかを確かめる (手元の Go も使う。手元の DB は変えない。投入の時間も測るので、ほかの重い処理を動かさない)
[group('verify')]
verify-db-load:
    scripts/heavy.sh scripts/verify-db-load.sh

# 使い捨ての PostgreSQL とサーバーを起動し、ユーザー 5 万人のデータの人数と分布が決めたとおりかを確かめる (手元の Go も使う。手元の DB とサーバーは変えない)
[group('verify')]
verify-user-data:
    scripts/heavy.sh scripts/verify-user-data.sh

# サーバーをビルドして起動し、購入の API の決済のタイムアウトが 3 秒で返るかを確かめる (先に just db-load all でデータを入れておく。3 分ほどかかり、測る間はほかの重い処理を動かさない。DB に購入の記録と履歴が 1 行ずつ残る)
[group('verify')]
verify-payment-timeout:
    scripts/heavy.sh just _verify-payment-timeout

# verify-payment-timeout の中身。1 つのロックで包む理由は _verify-latency と同じ
_verify-payment-timeout: _server-up
    scripts/verify-payment-timeout.sh

# 使い捨ての PostgreSQL とサーバーを起動し、件数に比例する遅延が設定した式のとおりに伸びるかを確かめる (手元の Go も使う。全体で 30 分ほどかかり、測る間はほかの重い処理を動かさない)
[group('verify')]
verify-per-unit-latency:
    scripts/heavy.sh scripts/verify-per-unit-latency.sh

# 使い捨ての PostgreSQL とサーバーを起動し、負荷用の 12 の API の既定の遅延が仕様の範囲に出るかを確かめる (手元の Go も使う。全体で 14 分ほどかかる見込みで、測る間はほかの重い処理を動かさない)
[group('verify')]
verify-default-latency:
    scripts/heavy.sh scripts/verify-default-latency.sh

# サーバーをビルドして起動し、接続の使い回し、切断、上限、期限の動きと /metrics の接続の数を確かめる (先に just db-load all でデータを入れておく。2 分半ほどかかり、その間はほかの重い処理を動かさず、負荷用のポートにつながない)
[group('verify')]
verify-connections:
    scripts/heavy.sh just _verify-connections

# verify-connections の中身。起動と確認の間にほかの処理が入ると、別のサーバーを確かめるので、1 つのロックで包む
_verify-connections: _server-up
    scripts/verify-connections.sh

# サーバーをビルドして起動し、/metrics の件数、時間、注入した失敗の数、接続の累計が、送ったリクエストと一致するかを確かめる (先に just db-load all でデータを入れておく。起動のあと 2 分ほどかかり、測る間はほかの重い処理を動かさない)
[group('verify')]
verify-metrics:
    scripts/heavy.sh scripts/verify-metrics.sh

# サーバーをビルドして起動し、oha で測った百分位と待ち時間の数え落としが、設定した遅延と /metrics の平均の時間から計算した期待値と合うかを確かめる (先に just db-load all でデータを入れておく。起動のあと 6 分半ほど、測り直すと最大で 9 分ほどかかり、測る間はほかの重い処理を動かさない)
[group('verify')]
verify-expected-values:
    scripts/heavy.sh scripts/verify-expected-values.sh

# サーバーをビルドして起動し、1 つの行を取り合う API に同時に送ると、遅延が順番待ちで積み上がるかを確かめる (先に just db-load all でデータを入れておく。13 分ほどかかり、測る間はほかの重い処理を動かさない。限定アイテムの予約、購入、在庫、価格、販売期間、ランキングのスコア、レイドの HP と攻撃、討伐の記録、時刻、乱数、遅延、障害の設定は、初期状態に戻る)
[group('verify')]
verify-contention:
    scripts/heavy.sh just _verify-contention

# verify-contention の中身。verify-latency と同じ理由で、1 つのロックで包む
_verify-contention: _server-up
    scripts/verify-contention.sh

# 使い捨ての PostgreSQL とサーバーを起動し、シードと時刻を固定して同じ順に送ると、抽選の結果が同じになるかを確かめる (手元の Go も使う。既定の遅延で送るのは 6 回のうち 1 回だけで、残りは短い遅延にする)
[group('verify')]
verify-same-seed:
    scripts/heavy.sh scripts/verify-same-seed.sh
