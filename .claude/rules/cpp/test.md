---
paths:
  - "tests/**/*"
  - "libs/**/*.test.cpp"
  - "libs/test_support/**/*"
  - "scripts/test-*.sh"
  - "cmake/GhostUnitTest.cmake"
---

# C++ のテストの規約

## 対象

- GoogleTest のテスト。HTTP のクライアントは libcurl を使う
- API の定義とサーバーの照合 (`tests/api/`)。Schemathesis をコンテナで動かす
- 言語の決まりは `.claude/rules/cpp/common.md` も読む

## 守ること

### テストを書くかどうか

- 認証、入力、障害を確かめる順番と、競合、ロック、遅延の確認は、同じ確認に見えても、階層ごとに残す。この項目を、下の項目より優先する
- 型、`static_assert`、コンパイラーの警告、clang-tidy、CMake の検査、DB の制約で足りるなら、テストを書かない。省いたときは、代わりに見つける検査や制約の名前を報告に書く
- DB の制約違反を応答 (409 など) に変える処理は、制約があっても、テストで確かめる
- 共通の部品 (`http::parse_id` など) のテストにある値の一覧を、機能のテストとシナリオテストで繰り返さない。部品につながっていることを、1 つの値で確かめる
- 機能の中身 (SQL の文面や数) は、その機能のモジュールで確かめる。`admin` のように依存する側では、つなぎと順番だけを確かめる

### GoogleTest

- 単体テストは、実装の隣に `<名前>.test.cpp` で置き、`ghost_add_unit_test` で登録する。`tests/scenario/` には、サーバーと DB が要るテストだけを置く
- 1 つの実装のテストが大きくなったら、責務ごとに `<名前>_<責務>.test.cpp` に分けてよい。結合テストは `<名前>_<責務>.integration.test.cpp` にする。同じディレクトリにあるほかの実装の名前と、同じにならないようにする
- テストだけが使うヘッダーは、`src/` に `test_` で始まる名前で置く。CI は、この名前のヘッダーだけの変更では、依存するモジュールのテストを動かさない。製品のコードから読むと、configure が失敗する
- モジュールの間で共有するテストの補助は、`libs/test_support/` (`ghost::test_support`) に置き、使うテストの `LIBS` に足す。CI は、ここだけの変更でも、使う側のテストを動かす。段が最も上なので、製品のコードがリンクすると、configure が失敗する
- 機能ごとの偽の DB の接続と、行の準備 (`INSERT` など) は、`libs/test_support/` にまとめず、機能のテストに書く。テストの前提を、その場で読めるようにするため
- DB だけが要る結合テストは、実装の隣に `<名前>.integration.test.cpp` で置き、`ghost_add_integration_test` で登録する。接続先は、`scripts/test-db.sh` が渡す環境変数から読む
- `db/schema/` の表を使う結合テストは `GHOST_TEST_SCHEMA_DB_NAME` の DB につなぎ、表を作り直さない。使う表は、テストの始めに `TRUNCATE` で空にする。同じ表を消し合うので、結合テストは並列に動かさない。`GHOST_TEST_DB_NAME` は、自分で表を作るテスト (`libs/db` と `libs/server`) だけが使う
- シナリオテストは、`tests/scenario/<機能>.test.cpp` に置き、`tests/scenario/CMakeLists.txt` に足す
- スイートとテストの名前に `_` を使わない
- `TYPED_TEST_CASE` などの古い名前ではなく、`TYPED_TEST_SUITE` のように `SUITE` の名前を使う
- ループの中の検査には `SCOPED_TRACE` で値を付ける
- `ASSERT_*` は、今の関数を抜けるだけで、呼び出し元のテストは続く。補助の関数で使ったら、呼び出し側で `HasFatalFailure()` を確かめる

### シナリオテスト

- `tests/scenario/support/` の共通の部品で送り、確かめる。`load_client()` と `admin_client()` が、`scripts/test-scenario.sh` の渡す接続先につなぐ
- `TEST` ではなく、`ScenarioTest` を継いだ型と `TEST_F` で書く。テストごとに、始めに共有の状態を初期化し、負荷用のエンドポイントの遅延と切断、呼び出し先の障害を 0 にする。終わりに戻す処理は書かない。ランキングのスコアは行が多いので初期化されない。使うテストが、始めに `{"targets":["rankings"]}` で戻す
- 同時に送るときは、スレッドを自分で作らず、`support/concurrent_requests.hpp` の `send_together` を使う。送っている間に別の操作をするときだけ `ConcurrentRequests` を使う。結果は `count_outcomes` で数え、期待する件数の全体と比べる。成功の数が毎回変わるときは、出てよい結果の合計が、送った数と等しいことを確かめる
- 同時に送って合計、上限、二重の処理を確かめるテストは、`kConcurrentRounds` 回繰り返す。1 回では、競合が起きないことがあるため。回の始めに `reset_state` で共有の状態を戻し、ユーザーごとの状態は設定し直す。待つ場所を確かめるテストは繰り返さない
- 既定の遅延や障害を確かめるテストは、始めに `{"targets":["latency"]}` のように、要る対象だけを `/admin/reset` で戻す。戻さないと 0 のままで、`targets` を省くと、ほかの状態まで消える
- 負荷用のエンドポイントを足したら、`tests/scenario/support/scenario_test.cpp` の `kLoadEndpoints` に、障害の対象を足したら `scenario_test.hpp` の `kFaultTargets` にも足す。`per_unit_ms` を指定できるエンドポイントは、`kProportionalEndpoints` にも足す。`kLoadEndpoints` と `kProportionalEndpoints` は、忘れても失敗するテストがない
- ユーザーごとの状態は初期化されない。ファイルごとに使うユーザーの範囲を `tests/scenario/support/users.hpp` で割り当て、その中だけを変える。同時に送るテストで、自分の範囲では人数が足りないときなどは、共有の `kConcurrentUsers` を使ってよい。ほかのファイルも変えるので、使う状態を始めに戻す
- `ghost::` のモジュールをリンクしない。サーバーと同じ解析を使うと、同じ誤り方をして見逃す
- サーバーは、すべてのテストで 1 つを使い続ける。ほかのテストの順番と、先に送った件数に頼らない。`/metrics` は、`MetricsSnapshot` で送る前と後の差を確かめる
- サーバーの起動と DB の用意は `tests/scenario/compose.yaml` で変え、手元用の `compose.yaml` は変えない
- DB には、サーバーの起動の前に、負荷のときと同じ 5 万人のデータが入る。テスト用の小さいデータは作らない。SQL の生成に、手元の Go が要る
- サーバーの再起動や DB の停止が要る確認は、テストのコードではなく `scripts/test-scenario.sh` の、ctest のあとに足す

### API の定義との照合

- `scripts/test-api.sh` が、起動したサーバーに Schemathesis で送り、応答が `docs/api/*.openapi.yaml` と合うかを確かめる。値の正しさ、競合、遅延は、ほかのテストで確かめる
- 送るものは、定義にある制約の境目と、制約ごとの違反で決まり、毎回同じになる。乱数の値は送らない。サーバーの状態は `tests/api/hooks.py` が送る前に戻し、前に送ったもので合否が変わらないようにする
- エンドポイントを足したら、成功の応答が返る準備を `tests/api/hooks.py` に足す。成功を 1 回も見ていないエンドポイントがあると失敗する
- 不合格は、サーバーか定義を直してなくす。定義の型で表せないときだけ、条件を定義の説明に書き、`tests/api/hooks.py` に、その条件に当たるリクエストだけを外す式を足す。検査やエンドポイントを丸ごと外さない
- 不合格を再現するときは、`just test-api "POST /v1/rooms"` のように 1 つに絞って流す。記録は `tmp/logs/test-api/` に残る

### 時刻

- 単体テストで `sleep` しない。差し替えた時刻と、`std::latch` や条件変数で待つ
- サーバーの起動は、短い間隔で、期限を付けて確かめる
- 遅延の検査は、下限を厳しく、上限を緩くする

### 同時実行

- 開始を `std::barrier` か `std::latch` で揃える。シナリオテストでは、共通の部品が揃える。揃えないと、競合が起きないまま通ることがある
- 結合テストで同時に開く接続は 50 本以下にする。PostgreSQL の上限の既定は 100 で、超えると接続に失敗する
- 別のスレッドの中で `ASSERT_*` を使わない。結果を集め、`join` のあとに元のスレッドで検査する
- 成功の数だけでなく、ステータスごとの数の合計が、送った数と等しいことも確かめる
- たまに落ちるテストを、再試行で緑にしない。本物の競合の印になる

### libcurl

- ハンドルはスレッドごとに持つ。すべてのハンドルに `CURLOPT_NOSIGNAL` と時間の上限を設定する
- `curl_global_init` は、スレッドを作る前に 1 回だけ呼ぶ

### サニタイザー

- ASan と TSan は一緒に使えない。ビルドの出力先を分け、UBSan はどちらかと組み合わせる
- UBSan には `-fno-sanitize-recover=all` を付ける。付けないと、未定義動作を見つけても表示するだけで、テストが通る
- サニタイザー付きのビルドで負荷を測らない。`_FORTIFY_SOURCE` も付けない
- サーバーを動かすテストでは、指摘がサーバーの側に出る。`SIGTERM` で止め、終了コードとログの両方を確かめる。処理を打ち切って終わると、TSan の報告があっても終了コードが 0 になる

## 検証

どれもコンテナの中で動く。シナリオテストと、API の定義との照合の SQL の生成だけは、手元の Go で動く。

| 確認すること               | コマンド              | ファイルの変更                                  |
| -------------------------- | --------------------- | ----------------------------------------------- |
| 単体テスト (ASan と UBSan) | `just test-unit`      | `build/` だけ                                   |
| 単体テスト (TSan)          | `just test-unit-tsan` | `build/` だけ                                   |
| 結合テスト (ASan と UBSan) | `just test-db`        | `build/` だけ                                   |
| API の定義との照合 (ASan)  | `just test-api`       | `build/`、`db/generated/`、`tmp/logs/test-api/` |

- シナリオテストは `just test-scenario` (ASan と UBSan) と `just test-scenario-tsan` (TSan) で流せるが、手元で流すことは求めず、`main` の CI で確かめる (`.claude/rules/github-actions/ci.md`)
- `just test-unit "auth friend"` のようにモジュールを渡すと、それをリンクするテストだけをビルドして動かす。`auth:test` と書くと、`auth` 自身のテストだけにする。`test-unit-tsan` と `test-db` も同じ。省くと、単体テストか結合テストのうち、そのレシピのものをすべて動かす。シナリオテストはビルドしない。ないモジュールの名前を渡しても、すべてを動かすので、打ち間違いに気を付ける
- 手元では、まず `just test-unit "auth:test"` のように、変えたモジュールのテストだけを動かす。公開ヘッダーや振る舞いを変え、使う側も確かめたいときだけ `:test` を外す。土台のモジュール (`http`、`db` など) で外すと、ほぼすべてをビルドするので、使う側は CI で確かめる
- PR の CI の TSan は、`server`、`sim`、`db` のほかのモジュールだけを変えたときは動かない。ほかのモジュールで、ロック、atomic、スレッドを使うコードを変えたら、手元で `just test-unit-tsan "<モジュール>:test"` を流す
- `just test-api` は PR の CI で動かない。応答や定義を変えたら、`just test-api "POST /v1/rooms"` のように、変えたエンドポイントに絞って手元で流す。全体を流す条件は `.claude/rules/github-actions/ci.md` と `.claude/rules/container/docker.md` に従う
- ビルドしていないテストは、ラベルのない `<ターゲット>_NOT_BUILT` になり、`ctest -L` では失敗せずに外れる。一部だけをビルドするときは、`scripts/test-labeled.sh` を使う
- 渡したモジュールをリンクするテストがないときと、`:test` で自身のテストがないときは、何も動かさずに成功する。`app` は、PR の CI のサーバーのイメージのジョブで確かめる。手元の `just build app` は、テストを除くほぼすべてをビルドする
- 上を除き、テストが 0 件のときに失敗する設定にする。CTest は、既定では 0 件でも成功する

## 公式ドキュメント

- [Schemathesis の設定](https://schemathesis.readthedocs.io/en/stable/reference/configuration/) と [フック](https://schemathesis.readthedocs.io/en/stable/reference/hooks/): API の定義との照合を変えるとき
- [GoogleTest FAQ](https://google.github.io/googletest/faq.html): 名前の付け方と、`ASSERT_*` の制限
- [Advanced GoogleTest Topics](https://google.github.io/googletest/advanced.html): 補助の関数、スレッド、繰り返しの実行
- [libcurl thread safety](https://curl.se/libcurl/c/threadsafe.html): 複数のスレッドから送るとき
- [UndefinedBehaviorSanitizer](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html): サニタイザーの設定を変えるとき
- [GCC の計装のオプション](https://gcc.gnu.org/onlinedocs/gcc/Instrumentation-Options.html): 組み合わせられるものを調べるとき
