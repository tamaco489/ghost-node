package main

import (
	"crypto/sha256"
	"fmt"
	"iter"
	"strings"
	"testing"
)

// 出力の形を読めるように、2 人分だけを比べる。全員分の値は、TestWriteUserTablesの全員分のハッシュ が比べる。
func TestWriteUserTables(t *testing.T) {
	var tables []userTable
	for _, u := range userTables(testCatalog(t))[1:] {
		u.rows = onlyUsers(u.rows, 2, 50000)
		tables = append(tables, u)
	}
	var b strings.Builder
	if err := writeUserTables(&b, tables); err != nil {
		t.Fatal(err)
	}
	assertGolden(t, "testdata/user_tables.golden.sql", b.String())
}

// 2 人分の比較では、2 人が当たらない項目 (進行中のクエストなど) の変化に気づけないので、全員分を表ごとのハッシュで比べる。
func TestWriteUserTablesの全員分のハッシュ(t *testing.T) {
	c := testCatalog(t)
	// testdata のクエストは 1 件で、どの乱数でも同じ番号になるので増やす
	c.questIDs = []int64{1, 2, 3}
	var b strings.Builder
	for _, u := range userTables(c) {
		hash := sha256.New()
		if err := writeUserTables(hash, []userTable{u}); err != nil {
			t.Fatal(err)
		}
		fmt.Fprintf(&b, "%x  %s\n", hash.Sum(nil), u.table.name)
	}
	assertGolden(t, "testdata/user_tables.golden.sha256", b.String())
}

func onlyUsers(rows iter.Seq[row], first, second int64) iter.Seq[row] {
	return func(yield func(row) bool) {
		for r := range rows {
			if id := r.integer(colUserID); id != first && id != second {
				continue
			}
			if !yield(r) {
				return
			}
		}
	}
}
