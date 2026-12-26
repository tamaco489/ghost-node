package user

import (
	"testing"
	"time"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/source"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func testData(t *testing.T) schema.Dataset {
	t.Helper()
	data, _, err := source.Read(testutil.MasterDir)
	if err != nil {
		t.Fatal(err)
	}
	return data
}

func testCatalog(t *testing.T) catalog {
	t.Helper()
	c, err := newCatalog(testData(t))
	if err != nil {
		t.Fatal(err)
	}
	return c
}

// countByUser は、1 人ずつの行の数を、番号で引けるように返す。行のない人は 0 になる。0 番は使わない。
func countByUser(t *testing.T, u userTable) []int {
	t.Helper()
	counts := make([]int, 50001)
	for r := range u.rows {
		id := r.Integer(schema.ColUserID)
		if id < 1 || id > 50000 {
			t.Fatalf("ユーザー %d はいない", id)
		}
		counts[id]++
	}
	return counts
}

// assertUniform は、low から high までの値がすべて出て、どれも平均の 3/4〜5/4 の回数に入ることを確かめる。
func assertUniform(t *testing.T, counts map[int64]int, low, high int64) {
	t.Helper()
	total := 0
	for value, n := range counts {
		if value < low || value > high {
			t.Errorf("範囲の外の値がある: %d が %d 回", value, n)
		}
		total += n
	}
	mean := total / int(high-low+1)
	for value := low; value <= high; value++ {
		if n := counts[value]; n < mean*3/4 || n > mean*5/4 {
			t.Errorf("%d が偏っている: %d 回 (平均 %d 回)", value, n, mean)
		}
	}
}

// assertPastTimes は、すべての行の column が、2026-01-01 から 2026-11-30 までの各月に散らばることを確かめる。
func assertPastTimes(t *testing.T, u userTable, column string) {
	t.Helper()
	from := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	until := time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	months := map[int64]int{}
	for r := range u.rows {
		at, _ := r.Values[column].(time.Time)
		if at.Before(from) || !at.Before(until) {
			t.Fatalf("%s が範囲の外にある: %v", column, r.Values)
		}
		months[int64(at.UTC().Month())]++
	}
	assertUniform(t, months, 1, 11)
}

// assertFixedCounts は、low から high までの人だけが、ちょうど want 行を持つことを確かめる。
func assertFixedCounts(t *testing.T, counts []int, low, high, want int) {
	t.Helper()
	for id, n := range counts {
		if (n == want) != (low <= id && id <= high) {
			t.Errorf("ユーザー %d の行の数が違う: %d", id, n)
		}
	}
}

// outputError は、dir の CSV からユーザーの SQL を作れるかを確かめ、誤りを返す。
func outputError(dir string) error {
	data, _, err := source.Read(dir)
	if err != nil {
		return err
	}
	_, err = Output(data, "")
	return err
}
