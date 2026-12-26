---
paths:
  - "db/**/*"
  - "scripts/db-*.sh"
---

# DB へのデータ投入の規約

## 対象

- psql でのテーブルの作り直しと、データの投入
- テーブルの定義は `.claude/rules/db/schema.md` も読む
- PostgreSQL のコンテナの設定は `.claude/rules/container/docker.md` も読む
- シェルの書き方は `.claude/rules/code/justfile.md`、SQL の生成は `.claude/rules/go/sqlgen.md` も読む

## 守ること

### 流れ

投入は `just db-load <master|users|all>` (`scripts/db-load.sh`) だけで行い、次の順番を変えない。

1. サーバーが止まっていて、DB に接続できることを確かめる。サーバーは、4 の直前にもう一度確かめる
2. `scripts/db-gen.sh` で SQL を生成する。スクリプトを直接実行しても飛ばされないように、`just` の依存ではなく、スクリプトの中で呼ぶ
3. コンテナから見える SQL が手元のものと同じことと、作り直さない側の表があることを確かめる。別の作業用のコピーで起動した DB に、違う SQL を流さないため
4. 定義、データ、共有の表への写し、ユーザーの表の検査を、この順に 1 つのトランザクションで流す。定義もデータも、マスター、共有、ユーザーの順に並べる
5. 確定したあとに、`VACUUM (ANALYZE)` を別の psql で流す

- シナリオテストと、API の定義との照合の使い捨ての DB にも、`scripts/test-scenario.sh` と `scripts/test-api.sh` が `scripts/db-load.sh all` で入れる。手順を 2 つ持たない
- 手元以外の DB に入れるときは、投入先を環境変数 `COMPOSE_PROJECT_NAME`、`COMPOSE_FILE`、`COMPOSE_ENV_FILES` で渡す。渡し漏れると手元の DB の表を作り直すので、同じ環境変数で見える `db` のコンテナが、自分で起動したものであることを、呼ぶ側が先に確かめる
- 流すファイルは、`db/schema/` と `db/generated/` で同じ名前にする。`master` は `master.sql` と `shared.sql`、`users` は `shared.sql` と `users.sql`、`all` は 3 つすべて
- 共有の表 (`shared.sql`) は、どの対象でも作り直す。片方だけを投入したときの食い違いが残らないため
- 生成した `shared.sql` は、レイドとギルドの行だけを入れる。`limited_item_stocks` と `ranking_events` はマスターから、`ranking_scores` は `ranking_initial_scores` から写す
- 4 の最後の検査は、ユーザーの表が指すマスターの ID があり、所持品の数量と枠の数がマスターに合うかを数える。1 件でも外れたら、すべて取り消す。外部キーを張らないので、`db/schema/users.sql` にマスターの ID を指す列を足したら、この検査にも足す
- 4 までに SQL の誤りなどで失敗したら、DB を変えない。どの段で失敗しても 0 以外で終わり、次にすることを出す
- Ctrl-C などで途中で止めたときは、コンテナの中の psql が動き続け、確定することがある。もう一度流す
- SQL のファイルを足したら、`scripts/db-load.sh` の流す一覧にも足す。一覧にないファイルがあると、DB に触る前に失敗する
- 表を消すか名前を変えるときは、古い名前の `DROP TABLE IF EXISTS` を残すか、手で消す。今の定義にない表は、`all` でも残る
- サーバーのコンテナは、`exited` と `dead` のほかは動いているとみなす。起動や再起動の途中に、表を作り直さないため
- `master_meta` の `loaded_at` は、`-v loaded_at=<日時>` で渡す
- `db/schema/` の表は、`CREATE TABLE <名前> (` を行の先頭から書く。作り直さない側の表の名前を、ここから読む。ほかの書き方だと失敗する
- データを消すだけのレシピは作らない

### psql

- 投入では、いつも `--no-psqlrc --single-transaction -v ON_ERROR_STOP=1 -f <ファイル>` を付ける。`ON_ERROR_STOP` がないと、SQL が失敗して 1 行も入らなくても、終了コードは 0 になる
- SQL のファイルに `BEGIN` と `COMMIT` を書かない。`--single-transaction` とぶつかる
- SQL をパイプで渡さない。文の切れ目で途切れると、そこまでが確定し、終了コードも 0 になる。SQL のディレクトリを読み取り専用でマウントし、`-f` を並べる
- ほかの表から行を写す短い SQL は、`-f` と同じ psql に `-c` で渡す。`-c` は全体が 1 回で送られるので、途中で切れない
- 接続先は Compose のサービスに固定する。`DROP` を含む処理では、`lock_timeout` も付ける
- コンテナの中の `psql` にも `-h 127.0.0.1` を付ける。付けないと、初期化中の一時的なサーバーにつながることがある
- `VACUUM (ANALYZE)` は、表を絞らず DB 全体に流す。統計がないと実行計画が悪くなり、作り直しでカタログに溜まった行の自動の VACUUM が、負荷テストに重なる

## 検証

| 確認すること                                                       | コマンド             | ファイルの変更              |
| ------------------------------------------------------------------ | -------------------- | --------------------------- |
| シェルの検査                                                       | `just shell-lint`    | なし                        |
| 投入とサーバーの起動                                               | `just test-scenario` | `build/` と `db/generated/` |
| SQL の生成の再現性 (`db-gen.sh` か `db-gen-check.sh` を変えたとき) | `just db-gen-check`  | `db/generated/`             |
| DB の起動 (`db-up.sh` を変えたとき)                                | `just server-check`  | なし                        |

- `just server-check` は、先に `just db-up` と `just db-load all` でデータを入れ、`just db-down` で止めてから流す。`just db-load` は手元の DB を作り直すので、残したいデータがないかを確かめる
- 投入の処理を変えたら、わざと壊した SQL で、終了コードが 0 以外になり、データが変わらないことを確かめる

## 公式ドキュメント

- [Compose の環境変数](https://docs.docker.com/compose/how-tos/environment-variables/envvars/): 投入先の渡し方を変えるとき
- [psql](https://www.postgresql.org/docs/18/app-psql.html): 投入のコマンドを変えるとき
- [データの投入](https://www.postgresql.org/docs/18/populate.html): 投入を速くしたいとき
