package main

import (
	"cmp"
	"fmt"
	"io"
	"iter"
	"slices"
	"strings"
)

// 1 文に入れる行の上限
const rowsPerInsert = 1000

// writeInserts は、rows を主キーの順に並べて、INSERT の文にする。行がなければ何も書かない。
func writeInserts(w io.Writer, t table, rows []row) error {
	_, err := writeOrderedInserts(w, t, slices.Values(sortedByKey(t, rows)))
	return err
}

// writeOrderedInserts は、主キーの順に並んでいる rows を、受け取った順に INSERT の文にし、最後の行を返す。
// 全部の行をメモリに載せなくて済む。並べ直さないので、主キーが前の行より大きくなければ誤りにする。
func writeOrderedInserts(w io.Writer, t table, rows iter.Seq[row]) (row, error) {
	names := t.columnNames()
	lines := make([]string, 0, rowsPerInsert)
	flush := func() error {
		_, err := fmt.Fprintf(w, "\nINSERT INTO %s (%s) VALUES\n%s;\n", t.name, strings.Join(names, ", "), strings.Join(lines, ",\n"))
		if err != nil {
			return fmt.Errorf("%s の INSERT を書けない: %w", t.name, err)
		}
		lines = lines[:0]
		return nil
	}

	var last row
	for r := range rows {
		if last.values != nil && compareKeys(t, last, r) >= 0 {
			return row{}, fmt.Errorf("%s の行が主キーの順に並んでいないか、重複している: %v の次が %v", t.name, last.values, r.values)
		}
		last = r
		line, err := rowLiteral(names, r)
		if err != nil {
			return row{}, err
		}
		lines = append(lines, line)
		if len(lines) == rowsPerInsert {
			if err := flush(); err != nil {
				return row{}, err
			}
		}
	}
	if len(lines) == 0 {
		return last, nil
	}
	if err := flush(); err != nil {
		return row{}, err
	}
	return last, nil
}

func rowLiteral(names []string, r row) (string, error) {
	values := make([]string, 0, len(names))
	for _, name := range names {
		value, err := literal(r.values[name])
		if err != nil {
			return "", r.errorf(name, "%w", err)
		}
		values = append(values, value)
	}
	return "  (" + strings.Join(values, ", ") + ")", nil
}

func sortedByKey(t table, rows []row) []row {
	return slices.SortedStableFunc(slices.Values(rows), func(a, b row) int { return compareKeys(t, a, b) })
}

func compareKeys(t table, a, b row) int {
	for _, name := range t.key {
		// 主キーの列は整数か文字列。使わないほうは、どちらの行も空の値になり、等しい
		order := cmp.Or(
			cmp.Compare(a.integer(name), b.integer(name)),
			cmp.Compare(a.text(name), b.text(name)),
		)
		if order != 0 {
			return order
		}
	}
	return 0
}
