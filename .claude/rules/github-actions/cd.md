---
paths:
  - ".github/workflows/cd-*.{yml,yaml}"
---

# CD の規約

## 対象

- `.github/workflows/cd-*.yaml`
- `.claude/rules/github-actions/common.md` も読む

何を配るかは決まっていない。ここには、何を配っても成り立つ決まりだけを書く。決まるまで、配る workflow を作らない。

## 守ること

- 書き込みの権限は、配るジョブだけに付ける。ビルドとテストのジョブに付けない。ビルドの間に動く第三者のコードに、配る権限を渡さないため
- 配る workflow ではキャッシュを使わない。中身が検証されないので、混ざったものを配るおそれがある
- ビルドは 1 回だけにし、テストしたものをそのまま配る。サニタイザー付きのビルドは配らない
- `concurrency` は `cancel-in-progress: false` にする。途中で止めると、半分だけ配った状態が残る。待てるのは既定で最後の 1 つなので、全部を順番に配るときは `queue: max` を書く
- 配ったバージョンを上書きしない。直したら番号を上げる
- secret を使うジョブには `environment` を付け、使えるブランチかタグを絞る

## 公式ドキュメント

- [Secure use reference](https://docs.github.com/en/actions/reference/security/secure-use): 権限を付けるとき
- [Concurrency](https://docs.github.com/en/actions/concepts/workflows-and-actions/concurrency): 順番に配るとき
- [Dependency caching](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching): キャッシュの危険を確かめるとき
- [Immutable releases](https://docs.github.com/en/code-security/concepts/supply-chain-security/immutable-releases): Release で配るとき
