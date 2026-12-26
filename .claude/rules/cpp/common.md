---
paths:
  - "libs/**/*"
  - "tests/**/*.{cpp,cc,h,hpp}"
  - "**/CMakeLists.txt"
  - "CMakePresets.json"
  - "cmake/**/*"
  - ".clang-tidy"
  - ".clang-format"
---

# C++ の共通の規約

## 対象

- すべての C++ のコードと、CMake の設定
- ソケットと HTTP は `.claude/rules/cpp/network.md`、DB は `.claude/rules/cpp/postgresql.md`、テストは `.claude/rules/cpp/test.md` も読む

## 特性

- C++20 で書き、Linux のコンテナの中でビルドして動かす。手元は arm64、CI は x64 になる
- 負荷テストの物差しなので、意図しない遅延や失敗は、性能の問題ではなく誤りとして扱う
- 決めた場所で遅延や失敗をわざと起こす処理は、不具合ではない

## 守ること

### モジュール

- `libs/<モジュール>/` ごとに CMake のターゲットを 1 つ作る。公開ヘッダーは `include/ghost/<モジュール>/`、実装と非公開のヘッダーは `src/` に置き、namespace をディレクトリとそろえる
- モジュールを足したら、`libs/CMakeLists.txt` の一覧にも足す
- ターゲットは `ghost_add_library` か `ghost_add_executable` で作る。`add_library` を直接使うと、警告とサニタイザーが付かない
- モジュールには段の番号を付け、番号が自分より小さいモジュールだけに依存する。同じ段どうしも依存しない。破ると configure が失敗する
- ほかのモジュールは `ghost::<モジュール>` で参照する。公開ヘッダーに型が出る依存だけを `PUBLIC` にし、ほかは `PRIVATE` にする

### CMake の書き方

- 同じことができる書き方が複数あるときは、引数の役割を見出し (`TARGET`、`PROPERTY` など) で示す形を使う。引数の順番を知らなくても読めるようにするため
- ターゲットのプロパティは、`get_property(<変数> TARGET <ターゲット> PROPERTY <項目>)` と `set_property(TARGET <ターゲット> PROPERTY <項目> <値>)` で読み書きする。`get_target_property` と `set_target_properties` は使わない
- `get_property` は、項目がないと変数を未定義にする。`<変数>-NOTFOUND` にはならない。項目がないかは `if("${<変数>}" STREQUAL "")` で判定する。引用符と `${}` を省くと変数名との比較になり、`if(NOT <変数>)` は値の `0` も項目なしと扱うため

### 型の書き方

- 右辺から型が見えない所では、`auto` を使わずに型を書く。範囲 for の変数と、引数も同じ。関数の宣言を開かずに、その行だけで読めるようにするため

  ```cpp
  const auto now = clock.now();                   // NG
  const sim::Clock::TimePoint now = clock.now();  // OK
  ```

- `auto` を使ってよいのは、次のときだけにする
  - 右辺に型が見える。`get<std::int64_t>()`、`std::get_if<http::Error>()`、`std::make_unique<T>()`、`static_cast<T>()`、`T{...}` など。同じ型を 2 回書かずに済む
  - 型を書けない。分割代入、ラムダを入れる変数、どの型でも受けるラムダの引数、型が決まらないテンプレートの中
- 書く型は、推測せず、関数の宣言で確かめる。違う型を書いても、エラーにならずに変換やコピーが起きることがある
  - `std::map` の要素は `std::pair<const K, V>`。`const std::pair<K, V>&` で受けると、コピーになる。範囲 for では警告が出てビルドが失敗するが、ほかの所では出ない
  - 参照を返す関数の結果を、参照の付かない型で受けると、コピーになる

### 寿命

- `std::string_view` と `std::span` をメンバーに保存しない。受信バッファーや DB の結果を指す値を使い続けるときは、`std::string` にコピーする
- 範囲 for の右側に、一時オブジェクトのメンバーを書かない。`foo()` が値を返すと C++20 では未定義動作になり、コンパイラーの警告も出ない

  ```cpp
  for (const Item& x : foo().items()) {}  // NG: foo() の値はループの前に消える

  const Result result = foo();            // OK
  for (const Item& x : result.items()) {}
  ```

- この形は、`.clang-tidy` の `CustomChecks` に書いた `custom-range-for-lifetime` が見つける。`const Item& x = foo().at(0);` のように参照の変数で受ける形、`->` を挟む形、一時オブジェクトを引数に取って参照を返す関数、4 段以上の呼び出し、参照を返す呼び出しの結果からメンバーを取る形 (`load().value().items`、`(*load()).items`)、波かっこで作った一時オブジェクトの `operator[]`、一時オブジェクトの `std::string` や `std::vector` から作った view を通して、切り出しや要素の取り出しをする形は見つからない

- 別のスレッドや、あとで動く処理に渡すラムダで、ローカル変数を参照でキャプチャしない

### 資源

- fd、DB の接続と結果、libcurl のハンドルは、専用の型で包み、デストラクターで解放する。コピーは `= delete` にする
- 所有するポインターは `std::make_unique` か `std::make_shared` で作る。`std::unique_ptr<int> p(new int(1))` のように、変数の宣言で直接渡す `new` は、clang-tidy で見つからない
- `close` が `EINTR` で失敗しても、もう一度閉じない。Linux では fd はすでに解放されていて、ほかのスレッドの fd を閉じるおそれがある
- 集成体の項目には、省いてよいものだけに初期値を付ける。付けると、指示付き初期化で渡し忘れても警告が出ない。

### 並行処理

- ロックを持ったまま、SQL、ソケット、遅延の注入、コールバックを実行しない
- スレッドは `std::jthread` で作り、止まっている待ちを起こす手段も用意する。停止の要求だけでは、`epoll_wait` のようなシステムコールは戻らない
- `std::jthread` のメンバーは最後に宣言する。先に壊れるほかのメンバーを、動いているスレッドが触らないようにするため
- 条件変数は述語つきで待つ。`std::stop_token` を渡すときは `std::condition_variable_any` を使う
- 「読んでから減らす」を 2 回の操作に分けない。1 つの atomic の操作か、ロックの中で行う
- `SIGINT` と `SIGTERM` は、スレッドを作る前にマスクする。シグナルハンドラーで、`printf`、メモリーの確保、ロックを使わない

### 時刻と乱数

- 時刻と乱数は引数で受け取る
- タイムアウト、注入する遅延、レイテンシは `std::chrono::steady_clock` で測る。差し替えられる時刻を使うと、時刻を固定したときにタイムアウトが働かなくなる
- 乱数の範囲への変換は 1 つの関数にまとめ、偏らないように範囲外を引き直す。標準ライブラリの分布は、結果が実装で変わりうるので使わない

### 数値と文字列

- 数への変換は `std::from_chars` を使い、エラーと、末尾まで読んだことの両方を確かめる。`15 foo` は 15 として成功する
- 外から来た数は、計算の前に範囲を確かめる。符号付き整数のあふれは未定義動作になる

### エラー

- 仕様にある失敗 (4xx を返すもの) は戻り値で、続けられない失敗は例外で表す
- 例外は 1 つのリクエストの境界で捕まえる。スレッドの関数の外に出ると、プロセスが落ちる
- 例外を握りつぶさない。無視するときは、理由をコメントに書く

### 引数の並べ方

- 引数が 3 つ以上の宣言と定義は、1 行に収まらなければ、1 行に 1 つずつ書く。折り返しの位置に意味があるように見えないようにするため。`.clang-format` の設定で、`just fmt` がそろえる。ラムダの引数は対象外で、2 行に詰まることがある

### 分岐

- C++ のコードで、`else` と `else if` を使わない。正しくない場合を先に片付け、本来の流れを一番浅い所に置く。置き換え方は、次の順に選ぶ
  1. 先に `return` か `continue` する `if`
  2. 値を決める所を関数に切り出し、その中で先に返す
  3. 独立した `if` を並べる。条件が重ならず、前の `if` の中で、あとの条件に使う値が変わらないときだけ。変わると、両方が動く
  4. 取りうる値が決まっているなら `switch`、名前と処理の対応なら対応表
- `if constexpr` の `else` と `else if`、`#if` の `#else` と `#elif` は使ってよい。型や設定で片方だけをコンパイルするときに、先に返す形では置き換えられないため

### 使わないもの

- C++23 の機能 (`std::expected`、`std::print`、`std::move_only_function` など) と、modules

### 機密情報

- ログと応答に、トークン、接続文字列、DB のエラーの文章を出さない

## 検証

どれもコンテナの中で動く。Mac で直したファイルの更新日時が、コンテナでは古く見え、ビルドし直されないことがある。直したのに結果が変わらないときは、コンテナの中でそのファイルを `touch` する。

| 確認すること | コマンド         | ファイルの変更 |
| ------------ | ---------------- | -------------- |
| ビルドと警告 | `just build`     | `build/` だけ  |
| 書式         | `just fmt-check` | なし           |
| 静的解析     | `just tidy`      | `build/` だけ  |

- `just build friend` のようにモジュールを渡すと、それと依存だけをビルドする。テストは含まない。省くと、すべてをビルドする
- Mac では、`build/` のほかに `~/Library/Caches/ghost-node/ccache` にもコンパイルの結果を残し、すべての worktree で使い回す。道具のコンテナを使うほかのレシピも同じ
- 手元の tidy は、`scripts/heavy.sh scripts/toolchain-run.sh scripts/tidy.sh libs/auth/src/auth.cpp` のように、変えた `.cpp` だけを渡す。ヘッダーを渡すと全体になるので、それを読む `.cpp` を渡す。`just tidy-pr` も、手元では全体になる
- 書式は clang-format、静的解析は clang-tidy に任せる。範囲 for の寿命も、同じ解析の中で `CustomChecks` が調べる。どれも設定ファイルを直下に置き、バージョンは Dockerfile で決める
- 警告は `-Wall -Wextra` に、少なくとも `-Wshadow`、`-Wconversion`、`-Wsign-conversion`、`-Wnon-virtual-dtor` を足す
- clang-tidy の検査と、使わない関数の一覧は `.clang-tidy` に書く。足すときは、全体の時間を前後で比べる。`clang-analyzer-*` は、時間が 3 倍以上になるので足さない
- `.clang-tidy` の `CustomChecks` か `scripts/tidy-*.sh` を変えたら、`just verify-range-for` で、誤りの形だけを見つけることを確かめる。`clang-tidy` を直接呼ばず、`scripts/tidy-clang.sh` を通す。引数の `--experimental-custom-checks` がないと、`CustomChecks` は警告もなく飛ばされる
- clang-tidy の指摘を抑えるときは `NOLINTNEXTLINE(<チェック名>)` のように名前を書き、理由を付ける
- `libs/`、`tests/`、CMake の設定を変えたら、`.claude/rules/cpp/test.md` の「検証」も実行する。サニタイザーの決まりもそこにある

## 公式ドキュメント

- [C++ Core Guidelines](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines): 設計や書き方に迷ったとき
- [range-based for](https://en.cppreference.com/w/cpp/language/range-for.html): 一時オブジェクトの寿命
- [std::scoped_lock](https://en.cppreference.com/w/cpp/thread/scoped_lock.html): ロックを書くとき
- [乱数の分布の規格](https://eel.is/c++draft/rand.dist.general): 乱数を扱うとき
- [clang-tidy のチェックの一覧](https://clang.llvm.org/extra/clang-tidy/checks/list.html): 指摘の意味を調べるとき
