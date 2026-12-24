package main

import (
	"slices"
	"strings"
	"testing"
)

func TestWriteInserts(t *testing.T) {
	products := masterTables[slices.IndexFunc(masterTables, func(t table) bool { return t.name == tableProducts })]
	cases := map[string]struct {
		rows int
		want []int // 1 文ごとの行の数
	}{
		"行がない":         {0, nil},
		"上限ちょうど":       {1000, []int{1000}},
		"上限を 1 行超える":   {1001, []int{1000, 1}},
		"上限の 2 倍と 1 行": {2001, []int{1000, 1000, 1}},
	}
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			rows := make([]row, c.rows)
			for i := range rows {
				rows[i] = row{values: map[string]any{colID: "a", colPaidGems: int64(1)}}
			}
			var b strings.Builder
			if err := writeInserts(&b, products, rows); err != nil {
				t.Fatal(err)
			}
			var got []int
			for statement := range strings.SplitSeq(b.String(), ";\n") {
				if statement != "" {
					got = append(got, strings.Count(statement, "\n  ("))
				}
			}
			if !slices.Equal(got, c.want) {
				t.Errorf("got %v, want %v", got, c.want)
			}
		})
	}
}
