package main

import (
	"io"
	"path/filepath"
)

const (
	sharedFileName = "shared.sql"

	raidStatusActive = "active"
)

// sharedTables は、複数のユーザーが取り合う行のうち、初期値を CSV で持つ表。
// CSV には初期値だけを書き、実行中に変わる列は sharedOutputTables で足す。
var sharedTables = []table{
	{
		name: tableRaids,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colName, parse: parseText},
			{name: colInitialMaxHP, parse: parseBigint},
		},
		key:    []string{colID},
		checks: []check{atLeast(colInitialMaxHP, 1)},
	},
	{
		name: tableGuilds,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colName, parse: parseText},
			{name: colCapacity, parse: parseInt},
			{name: colInitialSharedCoins, parse: parseBigint},
		},
		key: []string{colID},
		checks: []check{
			atLeast(colCapacity, 1),
			atLeast(colInitialSharedCoins, 0),
		},
	},
}

// sharedOutputTable は、CSV の行から作る表。table の列の順番は db/schema/shared.sql と同じにする。
type sharedOutputTable struct {
	table   table
	initial func(source row) map[string]any // CSV の行から、CSV にない列の初期値を作る
}

var sharedOutputTables = []sharedOutputTable{
	{
		table: table{
			name: tableRaids,
			columns: columnsOf(
				colID, colName, colInitialMaxHP, colMaxHP, colCurrentHP, colStatus, colDefeatedAt, colDefeatedByUserID,
			),
			key: []string{colID},
		},
		initial: func(source row) map[string]any {
			return map[string]any{
				colMaxHP:            source.values[colInitialMaxHP],
				colCurrentHP:        source.values[colInitialMaxHP],
				colStatus:           raidStatusActive,
				colDefeatedAt:       nil,
				colDefeatedByUserID: nil,
			}
		},
	},
	{
		table: table{
			name:    tableGuilds,
			columns: columnsOf(colID, colName, colCapacity, colMemberCount, colInitialSharedCoins, colSharedCoins),
			key:     []string{colID},
		},
		initial: func(source row) map[string]any {
			return map[string]any{
				colMemberCount: int64(0),
				colSharedCoins: source.values[colInitialSharedCoins],
			}
		},
	},
}

// rows は、CSV の行に、CSV にない列の初期値を足して返す。
func (s sharedOutputTable) rows(data dataset) []row {
	rows := make([]row, 0, len(data[s.table.name]))
	for _, source := range data[s.table.name] {
		values := s.initial(source)
		for _, name := range s.table.columnNames() {
			if value, ok := source.values[name]; ok {
				values[name] = value
			}
		}
		rows = append(rows, row{file: source.file, values: values, lines: source.lines})
	}
	return rows
}

func sharedOutput(data dataset, outputDir string) output {
	return output{
		path:  filepath.Join(outputDir, sharedFileName),
		write: func(w io.Writer) error { return writeShared(w, data) },
	}
}

func writeShared(w io.Writer, data dataset) error {
	if _, err := io.WriteString(w, "-- tools/sqlgen が db/master/ の CSV から生成したファイル。直接編集しない。\n"); err != nil {
		return err
	}
	for _, s := range sharedOutputTables {
		if err := writeInserts(w, s.table, s.rows(data)); err != nil {
			return err
		}
	}
	return nil
}
