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

func TestレイドとギルドのCSVの誤り(t *testing.T) {
	testutil.RunInvalidCases(t, readError, map[string]testutil.InvalidCase{
		"raids のヘッダーの順番が違う": {
			Edits: []testutil.Edit{{File: "raids.csv", Old: "id,name,", New: "name,id,"}},
			Want:  []string{`raids.csv:1: ヘッダーが "id,name,initial_max_hp" ではない: "name,id,initial_max_hp"`},
		},
		"raids の name が空欄": {
			Edits: []testutil.Edit{{File: "raids.csv", Old: "氷の巨竜", New: ""}},
			Want:  []string{"raids.csv:3:name: 空欄にできない"},
		},
		"raids の initial_max_hp が 0": {
			Edits: []testutil.Edit{{File: "raids.csv", Old: "10000000", New: "0"}},
			Want:  []string{"raids.csv:3:initial_max_hp: 1 以上ではない: 0"},
		},
		"raids の id が重複している": {
			Edits: []testutil.Edit{{File: "raids.csv", Old: "1,氷", New: "2,氷"}},
			Want:  []string{"raids.csv:3:id: 主キー (2) が 2 行目と重複している"},
		},
		"guilds の capacity が 0": {
			Edits: []testutil.Edit{{File: "guilds.csv", Old: "合,50000", New: "合,0"}},
			Want:  []string{"guilds.csv:2:capacity: 1 以上ではない: 0"},
		},
		"guilds の capacity が int に入らない": {
			Edits: []testutil.Edit{{File: "guilds.csv", Old: "合,50000", New: "合,2147483648"}},
			Want:  []string{`guilds.csv:2:capacity: int の整数ではない: strconv.ParseInt: parsing "2147483648": value out of range`},
		},
		"guilds の initial_shared_coins が負": {
			Edits: []testutil.Edit{{File: "guilds.csv", Old: "150000", New: "-1"}},
			Want:  []string{"guilds.csv:2:initial_shared_coins: 0 以上ではない: -1"},
		},
		"guilds の id が重複している": {
			Edits: []testutil.Edit{{File: "guilds.csv", Old: "6,大陸", New: "1,大陸"}},
			Want:  []string{"guilds.csv:3:id: 主キー (1) が 2 行目と重複している"},
		},
	})
}

func Test共有の表の列が表の定義と同じ(t *testing.T) {
	defs := testutil.ReadSchema(t, "shared.sql")
	data := testData(t)
	for _, s := range sharedOutputTables {
		t.Run(s.table.Name, func(t *testing.T) {
			testutil.AssertMatchesSchema(t, defs[s.table.Name], s.table, slices.Values(s.rows(data)))
		})
	}
	// CSV の列の型は、出力する表の列と同じ
	for _, table := range schema.SharedTables {
		for _, c := range table.Columns {
			want := testutil.SchemaColumn{Name: c.Name, TypeName: testutil.ParserTypeName(t, c.Parse), Nullable: c.Nullable}
			if !slices.Contains(defs[table.Name].Columns, want) {
				t.Errorf("%s の定義に %v の列がない", table.Name, want)
			}
		}
	}
}
