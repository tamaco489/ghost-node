// Package schema は、表と列の定義、1 行分の型、値の変換を持つ。
// 1 つの表の中の検査も持つ。
package schema

import (
	"slices"
)

// Table は、DB の表の形と、1 つの表の中で確かめる条件を持つ。
// CSV から読む表 (マスターと共有の表) なら、その CSV の形も持つ。
type Table struct {
	Name       string
	Columns    []Column
	Key        []string // 主キー。この順に並べて出力する
	checks     []check
	References []Reference
}

// Column は、表の 1 つの列。
type Column struct {
	Name  string
	Parse Parser
	// true の列だけ、空欄を NULL とする。
	// ほかの列の空欄は誤りにする
	Nullable bool
}

// Reference は、Column の値が、Target の表の id にあることを求める。
type Reference struct {
	Column string
	Target string
}

// FileName は、name の表の CSV のファイル名を返す。
func FileName(name string) string {
	return name + ".csv"
}

// FileName は、表の CSV のファイル名を返す。
func (t Table) FileName() string {
	return FileName(t.Name)
}

// ColumnNames は、列の名前を、定義の順に返す。
func (t Table) ColumnNames() []string {
	names := make([]string, 0, len(t.Columns))
	for _, c := range t.Columns {
		names = append(names, c.Name)
	}
	return names
}

// ColumnsOf は、CSV から読まない表の列を、名前だけで作る。
func ColumnsOf(names ...string) []Column {
	columns := make([]Column, 0, len(names))
	for _, name := range names {
		columns = append(columns, Column{Name: name})
	}
	return columns
}

// SourceTables は、CSV から読むすべての表。
var SourceTables = slices.Concat(MasterTables, SharedTables)
