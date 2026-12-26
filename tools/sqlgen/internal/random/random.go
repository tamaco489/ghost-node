package random

import (
	"math/bits"
	"math/rand/v2"
)

// 乱数のシード。変えると、生成するデータがすべて変わる。
const randomSeed = 20260101

// Stream は、乱数の列の番号。値を決める項目ごとに 1 つ使う。
// 列を分けるので、項目を足しても、ほかの項目の値は変わらない。使った番号を、別の項目に使い回さない。
type Stream uint64

const (
	StreamUserLowLevel  Stream = 1 // レベルの低い半分に入る人
	StreamUserLevel     Stream = 2
	StreamUserCreatedAt Stream = 3
	StreamUserExpired   Stream = 4 // トークンの期限が切れている人

	StreamWalletNoPaidGems Stream = 5 // 有償ジェムが 0 の人
	StreamWalletPaidGems   Stream = 6
	StreamWalletFreeGems   Stream = 7
	StreamWalletCoins      Stream = 8

	StreamStaminaOver      Stream = 9 // スタミナが最大を超えている人
	StreamStaminaCurrent   Stream = 10
	StreamStaminaUpdatedAt Stream = 11

	StreamInventoryCount      Stream = 12
	StreamInventoryItem       Stream = 13
	StreamInventoryQuantity   Stream = 14
	StreamInventoryAcquiredAt Stream = 15

	StreamPresentCount     Stream = 16
	StreamPresentReward    Stream = 17
	StreamPresentItem      Stream = 18
	StreamPresentQuantity  Stream = 19
	StreamPresentMessage   Stream = 20
	StreamPresentCreatedAt Stream = 21
	StreamPresentExpiresAt Stream = 22

	StreamQuestProgressUser      Stream = 23 // 進行中のクエストを持つ人
	StreamQuestProgressQuest     Stream = 24
	StreamQuestProgressStartedAt Stream = 25

	StreamHistoryCount     Stream = 26
	StreamHistoryType      Stream = 27
	StreamHistorySummary   Stream = 28
	StreamHistoryCreatedAt Stream = 29

	StreamFriendCount Stream = 30
	StreamFriendFixed Stream = 31 // フレンドの数を決めた人の相手
	StreamFriendPair  Stream = 32

	StreamRankingUser       Stream = 33 // ランキングの初期の参加者
	StreamRankingScore      Stream = 34
	StreamRankingAchievedAt Stream = 35
)

// New は、s の列を最初から返す。
//
// DOC: https://pkg.go.dev/math/rand/v2#PCG
func New(s Stream) *rand.Rand {
	return rand.New(rand.NewPCG(randomSeed, uint64(s)))
}

// Between は、low 以上 high 以下の整数を一様に選ぶ。
// 乱数と幅の積の上位 64 ビットを使うので、乱数をいつも 1 つだけ使い、n 番目の値は n 番目の乱数だけで決まる。
// Go の IntN は、偏りをなくすために乱数を引き直すことがあり、使う数が決まらない。ここの偏りは「幅 / 2^64」以下で、無視できる。
func Between(r *rand.Rand, low, high int64) int64 {
	offset, _ := bits.Mul64(r.Uint64(), uint64(high-low+1))
	return low + int64(offset)
}

// Sample は、first 以上 last 以下の番号から、ちょうど count 個を重複なしで選び、選んだ順に返す。
func Sample(r *rand.Rand, first, last, count int64) []int64 {
	ids := make([]int64, 0, last-first+1)
	for id := first; id <= last; id++ {
		ids = append(ids, id)
	}
	for i := range count {
		j := Between(r, i, int64(len(ids))-1)
		ids[i], ids[j] = ids[j], ids[i]
	}
	return ids[:count]
}

// Pick は、values から 1 つを一様に選ぶ。values は空にできない。
func Pick[T any](r *rand.Rand, values []T) T {
	return values[Between(r, 0, int64(len(values))-1)]
}

// Percent は、percent % の割合で true を返す。
func Percent(r *rand.Rand, percent int64) bool {
	return Between(r, 1, 100) <= percent
}
