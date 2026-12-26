package schema_test

import (
	"slices"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func TestマスターのCSVの列が表の定義と同じ(t *testing.T) {
	defs := testutil.ReadSchema(t, "master.sql")
	// master_meta は、CSV から作らない
	if want := len(schema.MasterTables) + 1; len(defs) != want {
		t.Errorf("定義の表の数が %d ではない: %d", want, len(defs))
	}
	for _, table := range schema.MasterTables {
		t.Run(table.Name, func(t *testing.T) {
			var got []testutil.SchemaColumn
			for _, c := range table.Columns {
				got = append(got, testutil.SchemaColumn{Name: c.Name, TypeName: testutil.ParserTypeName(t, c.Parse), Nullable: c.Nullable})
			}
			want := defs[table.Name]
			if !slices.Equal(got, want.Columns) {
				t.Errorf("列が違う\ngot:  %v\nwant: %v", got, want.Columns)
			}
			if !slices.Equal(table.Key, want.Key) {
				t.Errorf("主キーが違う: got %v, want %v", table.Key, want.Key)
			}
		})
	}
}
