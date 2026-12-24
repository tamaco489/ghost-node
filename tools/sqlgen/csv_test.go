package main

import (
	"strings"
	"testing"
)

func TestCSVの形の誤り(t *testing.T) {
	runInvalidCases(t, map[string]invalidCase{
		"列の名前が違う": {
			edits: []edit{{"quests.csv", "stamina_cost", "cost"}},
			want:  []string{`quests.csv:1: ヘッダーが "id,name,stamina_cost" ではない: "id,name,cost"`},
		},
		"列の順番が違う": {
			edits: []edit{{"products.csv", "id,paid_gems", "paid_gems,id"}},
			want:  []string{`products.csv:1: ヘッダーが "id,paid_gems" ではない: "paid_gems,id"`},
		},
		"列が多い": {
			edits: []edit{{"products.csv", "gems_2,2", "gems_2,2,3"}},
			want:  []string{"products.csv:2: 列の数が 2 ではない: 3"},
		},
		"列が少ない": {
			edits: []edit{{"products.csv", "gems_2,2", "gems_2"}},
			want:  []string{"products.csv:2: 列の数が 2 ではない: 1"},
		},
		"引用符が閉じていない": {
			edits: []edit{{"products.csv", "gems_10,1", `"gems_10,1`}},
			want:  []string{`products.csv:3: CSV として読めない: extraneous or missing " in quoted-field`},
		},
		"中身がない": {
			edits: []edit{{"quests.csv", "id,name,stamina_cost\n1,はじまりの森,1\n", ""}},
			want:  []string{"quests.csv:1: ヘッダーを読めない: EOF"},
		},
		"BOM がある": {
			edits: []edit{{"products.csv", "id,paid", "\ufeffid,paid"}},
			want:  []string{"products.csv:1: BOM が付いている"},
		},
		"NUL がある": {
			edits: []edit{{"products.csv", "gems_2", "gems\x002"}},
			want:  []string{"products.csv:2: NUL がある"},
		},
		"UTF-8 として正しくない": {
			edits: []edit{{"products.csv", "gems_2", "gems\xff"}},
			want:  []string{"products.csv:2: UTF-8 として正しくない"},
		},
		"改行が CRLF": {
			edits: []edit{{"products.csv", "gems_2,2\n", "gems_2,2\r\n"}},
			want:  []string{"products.csv:2: CR がある (改行は LF にする)"},
		},
		"NULL を許さない列が空欄": {
			edits: []edit{{"quests.csv", "はじまりの森", ""}},
			want:  []string{"quests.csv:2:name: 空欄にできない"},
		},
		"改行を含む値より後の行番号": {
			edits: []edit{{"items.csv", "20,水薬", "20,"}},
			want:  []string{"items.csv:7:name: 空欄にできない"},
		},
		"複数のファイルの誤りをまとめて返す": {
			edits: []edit{
				{"quests.csv", "森,1", "森,x"},
				{"products.csv", "gems_2,2", "gems_2,0"},
				{"products.csv", "gems_10,1", "gems:10,1"},
			},
			want: []string{
				`quests.csv:2:stamina_cost: int の整数ではない: strconv.ParseInt: parsing "x": invalid syntax`,
				"products.csv:2:paid_gems: 1 以上ではない: 0",
				`products.csv:3:id: ":" を含む: gems:10`,
			},
		},
		"ヘッダーの前の空行": {
			edits: []edit{{"products.csv", "id,paid", "\nid,paid"}},
			want:  []string{"products.csv:1: 空行がある"},
		},
		"ヘッダーのあとの空行": {
			edits: []edit{{"products.csv", "gems_2,2", "\ngems_2,2"}},
			want:  []string{"products.csv:2: 空行がある"},
		},
		"行の間に続く空行と、そのあとの誤り": {
			edits: []edit{{"products.csv", "gems_10,1", "\n\ngems_10,0"}},
			want: []string{
				"products.csv:3: 空行がある",
				"products.csv:4: 空行がある",
				"products.csv:5:paid_gems: 1 以上ではない: 0",
			},
		},
		"末尾の余分な空行": {
			edits: []edit{{"products.csv", "gems_10,1\n", "gems_10,1\n\n"}},
			want:  []string{"products.csv:4: 空行がある"},
		},
		"引用符の中の空行のあとの空行": {
			edits: []edit{{"quests.csv", "はじまりの森,1\n", "\"森\n\n奥\",1\n\n"}},
			want:  []string{"quests.csv:5: 空行がある"},
		},
	})
}

func Test引用符の中の空行は値として読む(t *testing.T) {
	got := generateMasterSQL(t, copyMaster(t, edit{"quests.csv", "はじまりの森", "\"\n森\n\n奥\n\""}))
	if want := "(1, '\n森\n\n奥\n', 1)"; !strings.Contains(got, want) {
		t.Errorf("%q がない:\n%s", want, got)
	}
}
