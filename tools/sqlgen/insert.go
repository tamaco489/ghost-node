package main

import (
	"cmp"
	"fmt"
	"io"
	"slices"
	"strings"
)

// 1 文に入れる行の上限
const rowsPerInsert = 1000

// writeInserts は、rows を主キーの順に並べて、INSERT の文にする。行がなければ何も書かない。
func writeInserts(w io.Writer, t table, rows []row) error {
	names := t.columnNames()
	for chunk := range slices.Chunk(sortedByKey(t, rows), rowsPerInsert) {
		lines := make([]string, 0, len(chunk))
		for _, r := range chunk {
			line, err := rowLiteral(names, r)
			if err != nil {
				return err
			}
			lines = append(lines, line)
		}
		_, err := fmt.Fprintf(w, "\nINSERT INTO %s (%s) VALUES\n%s;\n", t.name, strings.Join(names, ", "), strings.Join(lines, ",\n"))
		if err != nil {
			return fmt.Errorf("%s の INSERT を書けない: %w", t.name, err)
		}
	}
	return nil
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
	return slices.SortedStableFunc(slices.Values(rows), func(a, b row) int {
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
	})
}
