package main

import (
	"slices"
	"testing"
)

func TestRandomBetweenは両端を含む範囲から選ぶ(t *testing.T) {
	r := newRandom(streamUserLevel)
	counts := map[int64]int{}
	for range 6000 {
		counts[randomBetween(r, -1, 4)]++
	}
	for n := int64(-1); n <= 4; n++ {
		// 平均は 1000
		if counts[n] < 850 || counts[n] > 1150 {
			t.Errorf("%d が偏っている: %d 回", n, counts[n])
		}
	}
	if len(counts) != 6 {
		t.Errorf("範囲の外の値がある: %v", counts)
	}
}

func TestRandomSampleは重複なしで選ぶ(t *testing.T) {
	got := randomSample(newRandom(streamUserExpired), 11, 20, 10)
	if slices.IsSorted(got) {
		t.Errorf("順番が混ざっていない: %v", got)
	}
	slices.Sort(got)
	if want := []int64{11, 12, 13, 14, 15, 16, 17, 18, 19, 20}; !slices.Equal(got, want) {
		t.Errorf("got %v, want %v", got, want)
	}
	if got := randomSample(newRandom(streamUserExpired), 11, 20, 3); len(got) != 3 {
		t.Errorf("3 個ではない: %v", got)
	}
}
