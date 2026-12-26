package master

import (
	"io"
	"path/filepath"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/sqlfile"
)

const (
	// SharedFileName は、共有の表の SQL のファイル名。
	SharedFileName = "shared.sql"

	raidStatusActive = "active"
)

// sharedOutputTable は、CSV の行から作る表。table の列の順番は db/schema/shared.sql と同じにする。
type sharedOutputTable struct {
	table   schema.Table
	initial func(src schema.Row) map[string]any // CSV の行から、CSV にない列の初期値を作る
}

var sharedOutputTables = []sharedOutputTable{
	{
		table: schema.Table{
			Name: schema.TableRaids,
			Columns: schema.ColumnsOf(
				schema.ColID, schema.ColName, schema.ColInitialMaxHP, schema.ColMaxHP, schema.ColCurrentHP, schema.ColStatus, schema.ColDefeatedAt, schema.ColDefeatedByUserID,
			),
			Key: []string{schema.ColID},
		},
		initial: func(src schema.Row) map[string]any {
			return map[string]any{
				schema.ColMaxHP:            src.Values[schema.ColInitialMaxHP],
				schema.ColCurrentHP:        src.Values[schema.ColInitialMaxHP],
				schema.ColStatus:           raidStatusActive,
				schema.ColDefeatedAt:       nil,
				schema.ColDefeatedByUserID: nil,
			}
		},
	},
	{
		table: schema.Table{
			Name:    schema.TableGuilds,
			Columns: schema.ColumnsOf(schema.ColID, schema.ColName, schema.ColCapacity, schema.ColMemberCount, schema.ColInitialSharedCoins, schema.ColSharedCoins),
			Key:     []string{schema.ColID},
		},
		initial: func(src schema.Row) map[string]any {
			return map[string]any{
				schema.ColMemberCount: int64(0),
				schema.ColSharedCoins: src.Values[schema.ColInitialSharedCoins],
			}
		},
	},
}

// rows は、CSV の行に、CSV にない列の初期値を足して返す。
func (s sharedOutputTable) rows(data schema.Dataset) []schema.Row {
	rows := make([]schema.Row, 0, len(data[s.table.Name]))
	for _, src := range data[s.table.Name] {
		values := s.initial(src)
		for _, name := range s.table.ColumnNames() {
			if value, ok := src.Values[name]; ok {
				values[name] = value
			}
		}
		rows = append(rows, schema.Row{File: src.File, Values: values, Lines: src.Lines})
	}
	return rows
}

// SharedOutput は、共有の表の SQL のファイルを返す。
func SharedOutput(data schema.Dataset, outputDir string) sqlfile.Output {
	return sqlfile.Output{
		Path:  filepath.Join(outputDir, SharedFileName),
		Write: func(w io.Writer) error { return writeShared(w, data) },
	}
}

func writeShared(w io.Writer, data schema.Dataset) error {
	if _, err := io.WriteString(w, "-- tools/sqlgen が db/master/ の CSV から生成したファイル。直接編集しない。\n"); err != nil {
		return err
	}
	for _, s := range sharedOutputTables {
		if err := sqlfile.WriteInserts(w, s.table, s.rows(data)); err != nil {
			return err
		}
	}
	return nil
}
