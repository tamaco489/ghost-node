package user

import (
	"math/rand/v2"
	"slices"
	"time"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
)

// randomCount は、id の人が持つ行の数を、low 以上 high 以下から選ぶ。
// fixed にある人は、決めた数にする。
func randomCount(r *rand.Rand, id, low, high int64, fixed map[int64]int64) int64 {
	n := random.Between(r, low, high)
	if count, ok := fixed[id]; ok {
		return count
	}
	return n
}

func randomPastTime(r *rand.Rand) time.Time {
	return time.Unix(random.Between(r, pastFrom.Unix(), pastUntil.Unix()), 0)
}

// randomPastTimes は、count 個の日時を古い順に返す。
// 1 人の行の番号を、古い順に振るために使う。
func randomPastTimes(r *rand.Rand, count int64) []time.Time {
	times := make([]time.Time, 0, count)
	for range count {
		times = append(times, randomPastTime(r))
	}
	slices.SortFunc(times, time.Time.Compare)
	return times
}

// randomUserSet は、全員の中から、ちょうど count 人を選ぶ。
func randomUserSet(s random.Stream, count int64) map[int64]bool {
	set := make(map[int64]bool, count)
	for _, id := range random.Sample(random.New(s), 1, userCount, count) {
		set[id] = true
	}
	return set
}
