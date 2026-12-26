package schema

import (
	"cmp"
	"slices"
)

// SortedByKey は、rows を t の主キーの順に並べた写しを返す。
func SortedByKey(t Table, rows []Row) []Row {
	return slices.SortedStableFunc(slices.Values(rows), func(a, b Row) int { return CompareKeys(t, a, b) })
}

// CompareKeys は、a と b を t の主キーで比べる。
func CompareKeys(t Table, a, b Row) int {
	for _, name := range t.Key {
		// 主キーの列は整数か文字列。
		// 使わないほうは、どちらの行も空の値になり、等しい
		order := cmp.Or(
			cmp.Compare(a.Integer(name), b.Integer(name)),
			cmp.Compare(a.Text(name), b.Text(name)),
		)
		if order != 0 {
			return order
		}
	}
	return 0
}
