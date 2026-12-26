package source

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func TestCSVの形の誤り(t *testing.T) {
	testutil.RunInvalidCases(t, readError, map[string]testutil.InvalidCase{
		"列の名前が違う": {
			Edits: []testutil.Edit{{File: "quests.csv", Old: "stamina_cost", New: "cost"}},
			Want:  []string{`quests.csv:1: ヘッダーが "id,name,stamina_cost" ではない: "id,name,cost"`},
		},
		"列の順番が違う": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "id,paid_gems", New: "paid_gems,id"}},
			Want:  []string{`products.csv:1: ヘッダーが "id,paid_gems" ではない: "paid_gems,id"`},
		},
		"列が多い": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2,2", New: "gems_2,2,3"}},
			Want:  []string{"products.csv:2: 列の数が 2 ではない: 3"},
		},
		"列が少ない": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2,2", New: "gems_2"}},
			Want:  []string{"products.csv:2: 列の数が 2 ではない: 1"},
		},
		"引用符が閉じていない": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_10,1", New: `"gems_10,1`}},
			Want:  []string{`products.csv:3: CSV として読めない: extraneous or missing " in quoted-field`},
		},
		"中身がない": {
			Edits: []testutil.Edit{{File: "quests.csv", Old: "id,name,stamina_cost\n1,はじまりの森,1\n", New: ""}},
			Want:  []string{"quests.csv:1: ヘッダーを読めない: EOF"},
		},
		"BOM がある": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "id,paid", New: "\ufeffid,paid"}},
			Want:  []string{"products.csv:1: BOM が付いている"},
		},
		"NUL がある": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2", New: "gems\x002"}},
			Want:  []string{"products.csv:2: NUL がある"},
		},
		"UTF-8 として正しくない": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2", New: "gems\xff"}},
			Want:  []string{"products.csv:2: UTF-8 として正しくない"},
		},
		"改行が CRLF": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2,2\n", New: "gems_2,2\r\n"}},
			Want:  []string{"products.csv:2: CR がある (改行は LF にする)"},
		},
		"NULL を許さない列が空欄": {
			Edits: []testutil.Edit{{File: "quests.csv", Old: "はじまりの森", New: ""}},
			Want:  []string{"quests.csv:2:name: 空欄にできない"},
		},
		"改行を含む値より後の行番号": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "20,水薬", New: "20,"}},
			Want:  []string{"items.csv:7:name: 空欄にできない"},
		},
		"複数のファイルの誤りをまとめて返す": {
			Edits: []testutil.Edit{
				{File: "quests.csv", Old: "森,1", New: "森,x"},
				{File: "products.csv", Old: "gems_2,2", New: "gems_2,0"},
				{File: "products.csv", Old: "gems_10,1", New: "gems:10,1"},
			},
			Want: []string{
				`quests.csv:2:stamina_cost: int の整数ではない: strconv.ParseInt: parsing "x": invalid syntax`,
				"products.csv:2:paid_gems: 1 以上ではない: 0",
				`products.csv:3:id: ":" を含む: gems:10`,
			},
		},
		"ヘッダーの前の空行": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "id,paid", New: "\nid,paid"}},
			Want:  []string{"products.csv:1: 空行がある"},
		},
		"ヘッダーのあとの空行": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2,2", New: "\ngems_2,2"}},
			Want:  []string{"products.csv:2: 空行がある"},
		},
		"行の間に続く空行と、そのあとの誤り": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_10,1", New: "\n\ngems_10,0"}},
			Want: []string{
				"products.csv:3: 空行がある",
				"products.csv:4: 空行がある",
				"products.csv:5:paid_gems: 1 以上ではない: 0",
			},
		},
		"末尾の余分な空行": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_10,1\n", New: "gems_10,1\n\n"}},
			Want:  []string{"products.csv:4: 空行がある"},
		},
		"引用符の中の空行のあとの空行": {
			Edits: []testutil.Edit{{File: "quests.csv", Old: "はじまりの森,1\n", New: "\"森\n\n奥\",1\n\n"}},
			Want:  []string{"quests.csv:5: 空行がある"},
		},
	})
}
