package master

import (
	"slices"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func TestWriteShared(t *testing.T) {
	testutil.AssertGolden(t, "testdata/shared.golden.sql", outputText(t, SharedOutput(testData(t), "")))
}

func Test共有の表の列が表の定義と同じ(t *testing.T) {
	defs := testutil.ReadSchema(t, "shared.sql")
	data := testData(t)
	for _, s := range sharedOutputTables {
		t.Run(s.table.Name, func(t *testing.T) {
			testutil.AssertMatchesSchema(t, defs[s.table.Name], s.table, slices.Values(s.rows(data)))
		})
	}
	// CSV の列の型と主キーは、出力する表と同じ
	for _, table := range schema.SharedTables {
		if !slices.Equal(table.Key, defs[table.Name].Key) {
			t.Errorf("%s の主キーが違う: got %v, want %v", table.Name, table.Key, defs[table.Name].Key)
		}
		for _, c := range table.Columns {
			want := testutil.SchemaColumn{Name: c.Name, TypeName: testutil.ParserTypeName(t, c.Parse), Nullable: c.Nullable}
			if !slices.Contains(defs[table.Name].Columns, want) {
				t.Errorf("%s の定義に %v の列がない", table.Name, want)
			}
		}
	}
}
