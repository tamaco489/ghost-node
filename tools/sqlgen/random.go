package main

import (
	"math/bits"
	"math/rand/v2"
)

// 乱数のシード。変えると、生成するデータがすべて変わる。
const randomSeed = 20260101

// stream は、乱数の列の番号。値を決める項目ごとに 1 つ使う。
// 列を分けるので、項目を足しても、ほかの項目の値は変わらない。使った番号を、別の項目に使い回さない。
type stream uint64

const (
	streamUserLowLevel  stream = 1 // レベルの低い半分に入る人
	streamUserLevel     stream = 2
	streamUserCreatedAt stream = 3
	streamUserExpired   stream = 4 // トークンの期限が切れている人

	streamWalletNoPaidGems stream = 5 // 有償ジェムが 0 の人
	streamWalletPaidGems   stream = 6
	streamWalletFreeGems   stream = 7
	streamWalletCoins      stream = 8

	streamStaminaOver      stream = 9 // スタミナが最大を超えている人
	streamStaminaCurrent   stream = 10
	streamStaminaUpdatedAt stream = 11

	streamInventoryCount      stream = 12
	streamInventoryItem       stream = 13
	streamInventoryQuantity   stream = 14
	streamInventoryAcquiredAt stream = 15

	streamPresentCount     stream = 16
	streamPresentReward    stream = 17
	streamPresentItem      stream = 18
	streamPresentQuantity  stream = 19
	streamPresentMessage   stream = 20
	streamPresentCreatedAt stream = 21
	streamPresentExpiresAt stream = 22

	streamQuestProgressUser      stream = 23 // 進行中のクエストを持つ人
	streamQuestProgressQuest     stream = 24
	streamQuestProgressStartedAt stream = 25

	streamHistoryCount     stream = 26
	streamHistoryType      stream = 27
	streamHistorySummary   stream = 28
	streamHistoryCreatedAt stream = 29

	streamFriendCount stream = 30
	streamFriendFixed stream = 31 // フレンドの数を決めた人の相手
	streamFriendPair  stream = 32

	streamRankingUser       stream = 33 // ランキングの初期の参加者
	streamRankingScore      stream = 34
	streamRankingAchievedAt stream = 35
)

// newRandom は、s の列を最初から返す。
//
// DOC: https://pkg.go.dev/math/rand/v2#PCG
func newRandom(s stream) *rand.Rand {
	return rand.New(rand.NewPCG(randomSeed, uint64(s)))
}

// randomBetween は、low 以上 high 以下の整数を一様に選ぶ。
// 乱数と幅の積の上位 64 ビットを使うので、乱数をいつも 1 つだけ使い、n 番目の値は n 番目の乱数だけで決まる。
// Go の IntN は、偏りをなくすために乱数を引き直すことがあり、使う数が決まらない。ここの偏りは「幅 / 2^64」以下で、無視できる。
func randomBetween(r *rand.Rand, low, high int64) int64 {
	offset, _ := bits.Mul64(r.Uint64(), uint64(high-low+1))
	return low + int64(offset)
}

// randomSample は、first 以上 last 以下の番号から、ちょうど count 個を重複なしで選び、選んだ順に返す。
func randomSample(r *rand.Rand, first, last, count int64) []int64 {
	ids := make([]int64, 0, last-first+1)
	for id := first; id <= last; id++ {
		ids = append(ids, id)
	}
	for i := range count {
		j := randomBetween(r, i, int64(len(ids))-1)
		ids[i], ids[j] = ids[j], ids[i]
	}
	return ids[:count]
}

// randomPick は、values から 1 つを一様に選ぶ。values は空にできない。
func randomPick[T any](r *rand.Rand, values []T) T {
	return values[randomBetween(r, 0, int64(len(values))-1)]
}

// randomPercent は、percent % の割合で true を返す。
func randomPercent(r *rand.Rand, percent int64) bool {
	return randomBetween(r, 1, 100) <= percent
}
