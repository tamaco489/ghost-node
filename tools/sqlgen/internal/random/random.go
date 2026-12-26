// Package random は、固定のシードの乱数を持つ。
package random

import (
	"math/bits"
	"math/rand/v2"
)

// 乱数のシード。変えると、生成するデータがすべて変わる。
const seed = 20260101

// Stream は、乱数の列の番号。値を決める項目ごとに 1 つ使う。
// 列を分けるので、項目を足しても、ほかの項目の値は変わらない。
// 使った番号を、別の項目に使い回さない。
type Stream uint64

// New は、s の列を最初から返す。
//
// DOC: https://pkg.go.dev/math/rand/v2#PCG
func New(s Stream) *rand.Rand {
	return rand.New(rand.NewPCG(seed, uint64(s)))
}

// Between は、low 以上 high 以下の整数を一様に選ぶ。
// 乱数と幅の積の上位 64 ビットを使う。
// そのため、乱数をいつも 1 つだけ使い、n 番目の値は n 番目の乱数だけで決まる。
// Go の IntN は、偏りをなくすために乱数を引き直すことがある。
// 引き直すと、使う数が決まらない。
// ここの偏りは「幅 / 2^64」以下で、無視できる。
func Between(r *rand.Rand, low, high int64) int64 {
	offset, _ := bits.Mul64(r.Uint64(), uint64(high-low+1))
	return low + int64(offset)
}

// Sample は、first 以上 last 以下の番号から選ぶ。
// 重複なしで、ちょうど count 個を選ぶ。
// 選んだ順に返す。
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
