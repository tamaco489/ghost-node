package main

import "testing"

func TestWriteShared(t *testing.T) {
	assertGolden(t, "testdata/shared.golden.sql", outputText(t, sharedOutput(testData(t), "")))
}

func TestレイドとギルドのCSVの誤り(t *testing.T) {
	runInvalidCases(t, map[string]invalidCase{
		"raids のヘッダーの順番が違う": {
			edits: []edit{{"raids.csv", "id,name,", "name,id,"}},
			want:  []string{`raids.csv:1: ヘッダーが "id,name,initial_max_hp" ではない: "name,id,initial_max_hp"`},
		},
		"raids の name が空欄": {
			edits: []edit{{"raids.csv", "氷の巨竜", ""}},
			want:  []string{"raids.csv:3:name: 空欄にできない"},
		},
		"raids の initial_max_hp が 0": {
			edits: []edit{{"raids.csv", "10000000", "0"}},
			want:  []string{"raids.csv:3:initial_max_hp: 1 以上ではない: 0"},
		},
		"raids の id が重複している": {
			edits: []edit{{"raids.csv", "1,氷", "2,氷"}},
			want:  []string{"raids.csv:3:id: 主キー (2) が 2 行目と重複している"},
		},
		"guilds の capacity が 0": {
			edits: []edit{{"guilds.csv", "合,50000", "合,0"}},
			want:  []string{"guilds.csv:2:capacity: 1 以上ではない: 0"},
		},
		"guilds の capacity が int に入らない": {
			edits: []edit{{"guilds.csv", "合,50000", "合,2147483648"}},
			want:  []string{`guilds.csv:2:capacity: int の整数ではない: strconv.ParseInt: parsing "2147483648": value out of range`},
		},
		"guilds の initial_shared_coins が負": {
			edits: []edit{{"guilds.csv", "150000", "-1"}},
			want:  []string{"guilds.csv:2:initial_shared_coins: 0 以上ではない: -1"},
		},
		"guilds の id が重複している": {
			edits: []edit{{"guilds.csv", "6,大陸", "1,大陸"}},
			want:  []string{"guilds.csv:3:id: 主キー (1) が 2 行目と重複している"},
		},
	})
}
