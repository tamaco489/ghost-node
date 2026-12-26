package sqlfile

import (
	"cmp"
	"fmt"
	"io"
	"iter"
	"slices"
	"strings"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

// 1 文に入れる行の上限
const rowsPerInsert = 1000

// WriteInserts は、rows を主キーの順に並べて、INSERT の文にする。行がなければ何も書かない。
func WriteInserts(w io.Writer, t schema.Table, rows []schema.Row) error {
	_, err := WriteOrderedInserts(w, t, slices.Values(SortedByKey(t, rows)))
	return err
}

// WriteOrderedInserts は、主キーの順に並んでいる rows を、受け取った順に INSERT の文にし、最後の行を返す。
// 全部の行をメモリに載せなくて済む。並べ直さないので、主キーが前の行より大きくなければ誤りにする。
func WriteOrderedInserts(w io.Writer, t schema.Table, rows iter.Seq[schema.Row]) (schema.Row, error) {
	names := t.ColumnNames()
	lines := make([]string, 0, rowsPerInsert)
	flush := func() error {
		_, err := fmt.Fprintf(w, "\nINSERT INTO %s (%s) VALUES\n%s;\n", t.Name, strings.Join(names, ", "), strings.Join(lines, ",\n"))
		if err != nil {
			return fmt.Errorf("%s の INSERT を書けない: %w", t.Name, err)
		}
		lines = lines[:0]
		return nil
	}

	var last schema.Row
	for r := range rows {
		if last.Values != nil && compareKeys(t, last, r) >= 0 {
			return schema.Row{}, fmt.Errorf("%s の行が主キーの順に並んでいないか、重複している: %v の次が %v", t.Name, last.Values, r.Values)
		}
		last = r
		line, err := rowLiteral(names, r)
		if err != nil {
			return schema.Row{}, err
		}
		lines = append(lines, line)
		if len(lines) == rowsPerInsert {
			if err := flush(); err != nil {
				return schema.Row{}, err
			}
		}
	}
	if len(lines) == 0 {
		return last, nil
	}
	if err := flush(); err != nil {
		return schema.Row{}, err
	}
	return last, nil
}

func rowLiteral(names []string, r schema.Row) (string, error) {
	values := make([]string, 0, len(names))
	for _, name := range names {
		value, err := Literal(r.Values[name])
		if err != nil {
			return "", r.Errorf(name, "%w", err)
		}
		values = append(values, value)
	}
	return "  (" + strings.Join(values, ", ") + ")", nil
}

// SortedByKey は、rows を t の主キーの順に並べた写しを返す。
func SortedByKey(t schema.Table, rows []schema.Row) []schema.Row {
	return slices.SortedStableFunc(slices.Values(rows), func(a, b schema.Row) int { return compareKeys(t, a, b) })
}

func compareKeys(t schema.Table, a, b schema.Row) int {
	for _, name := range t.Key {
		// 主キーの列は整数か文字列。使わないほうは、どちらの行も空の値になり、等しい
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
