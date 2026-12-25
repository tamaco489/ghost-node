package main

import (
	"slices"
	"testing"
)

func Test参照先がない(t *testing.T) {
	runInvalidCases(t, map[string]invalidCase{
		"quest_drops のクエスト": {
			edits: []edit{{"quest_drops.csv", "1,11,", "9,11,"}},
			want:  []string{"quest_drops.csv:2:quest_id: quests に id が 9 の行がない"},
		},
		"quest_drops のアイテム": {
			edits: []edit{{"quest_drops.csv", "1,11,", "1,99,"}},
			want:  []string{"quest_drops.csv:2:item_id: items に id が 99 の行がない"},
		},
		"recipes のアイテム": {
			edits: []edit{{"recipes.csv", "2,2,", "2,99,"}},
			want:  []string{"recipes.csv:3:output_item_id: items に id が 99 の行がない"},
		},
		"recipe_materials のレシピ": {
			edits: []edit{{"recipe_materials.csv", "2,11,1", "2,11,1\n9,11,1"}},
			want:  []string{"recipe_materials.csv:3:recipe_id: recipes に id が 9 の行がない"},
		},
		"recipe_materials のアイテム": {
			edits: []edit{{"recipe_materials.csv", "2,11,1", "2,99,1"}},
			want:  []string{"recipe_materials.csv:2:item_id: items に id が 99 の行がない"},
		},
		"gacha_items のガチャ": {
			edits: []edit{{"gacha_items.csv", "2,1,10000", "2,1,10000\n9,1,10000"}},
			want:  []string{"gacha_items.csv:5:gacha_id: gachas に id が 9 の行がない"},
		},
		"gacha_items のアイテム": {
			edits: []edit{{"gacha_items.csv", "2,1,10000", "2,99,10000"}},
			want:  []string{"gacha_items.csv:4:item_id: items に id が 99 の行がない"},
		},
		"login_bonus_rewards のアイテム": {
			edits: []edit{{"login_bonus_rewards.csv", "item,20", "item,99"}},
			want:  []string{"login_bonus_rewards.csv:3:item_id: items に id が 99 の行がない"},
		},
		"limited_items のアイテム": {
			edits: []edit{{"limited_items.csv", "1,1,0,0", "1,99,0,0"}},
			want:  []string{"limited_items.csv:2:item_id: items に id が 99 の行がない"},
		},
	})
}

func Test複数の表で分かる条件の誤り(t *testing.T) {
	runInvalidCases(t, map[string]invalidCase{
		"素材のないレシピ": {
			edits: []edit{
				{"recipe_materials.csv", "2,11,1\n", ""},
				{"recipe_materials.csv", "2,10,3\n", ""},
			},
			want: []string{"recipes.csv:3:id: 素材が recipe_materials に 1 つもない: 2"},
		},
		"中身のないガチャ": {
			edits: []edit{{"gacha_items.csv", "2,1,10000\n", ""}},
			want:  []string{"gachas.csv:3:id: 中身が gacha_items に 1 つもない: 2"},
		},
		"確率の合計が 9999": {
			edits: []edit{{"gacha_items.csv", "4000", "3999"}},
			want:  []string{"gachas.csv:2:id: ガチャ 1 の確率の合計が 10000 ではない: 9999"},
		},
		"確率の合計が 10001": {
			edits: []edit{{"gacha_items.csv", "4000", "4001"}},
			want:  []string{"gachas.csv:2:id: ガチャ 1 の確率の合計が 10000 ではない: 10001"},
		},
		"確率を読めないガチャは合計を確かめない": {
			edits: []edit{{"gacha_items.csv", "4000", ""}},
			want:  []string{"gacha_items.csv:2:probability: 空欄にできない"},
		},
		"ログインボーナスの途中の日の行がない": {
			edits: []edit{{"login_bonus_rewards.csv", "3,free_gems,,100\n", ""}},
			want:  []string{"login_bonus_rewards.csv: day が 3 の行がない"},
		},
		"ログインボーナスの最初の日の行がない": {
			edits: []edit{{"login_bonus_rewards.csv", "1,coins,,1\n", ""}},
			want:  []string{"login_bonus_rewards.csv: day が 1 の行がない"},
		},
		"ログインボーナスの 2 つの日の行がない": {
			edits: []edit{
				{"login_bonus_rewards.csv", "3,free_gems,,100\n", ""},
				{"login_bonus_rewards.csv", "5,free_gems,,200\n", ""},
			},
			want: []string{
				"login_bonus_rewards.csv: day が 3 の行がない",
				"login_bonus_rewards.csv: day が 5 の行がない",
			},
		},
		"day を読めない行があれば、ログインボーナスの欠けを確かめない": {
			edits: []edit{{"login_bonus_rewards.csv", "3,free_gems,,100", ",free_gems,,100"}},
			want:  []string{"login_bonus_rewards.csv:4:day: 空欄にできない"},
		},
		"限定アイテムの max_stack が 1 ではない": {
			edits: []edit{{"limited_items.csv", "1,1,0,0", "1,20,0,0"}},
			want:  []string{"limited_items.csv:2:item_id: アイテム 20 の max_stack が 1 ではない: 99"},
		},
		"ガチャの中身の max_stack が 1 ではない": {
			edits: []edit{{"gacha_items.csv", "2,1,10000", "2,20,10000"}},
			want:  []string{"gacha_items.csv:4:item_id: アイテム 20 の max_stack が 1 ではない: 99"},
		},
		"レシピ 1 の素材の max_stack が 20 回分に足りない": {
			edits: []edit{{"items.csv", "material,1,200", "material,1,199"}},
			want:  []string{"recipe_materials.csv:3:quantity: アイテム 10 の max_stack が、20 回分の 200 より小さい: 199"},
		},
		"読めない表があっても、ほかの表の誤りを返す": {
			edits: []edit{
				{"items.csv", "id,name", "name,id"},
				{"quest_drops.csv", "1,11,", "9,11,"},
			},
			want: []string{
				`items.csv:1: ヘッダーが "id,name,category,rarity,max_stack,stamina_recovery" ではない: "name,id,category,rarity,max_stack,stamina_recovery"`,
				"quest_drops.csv:2:quest_id: quests に id が 9 の行がない",
			},
		},
	})
}

// 今の共有の表に参照はないので、参照のある定義に差し替えて確かめる。
func Test共有の表の参照先も確かめる(t *testing.T) {
	original := sourceTables
	t.Cleanup(func() { sourceTables = original })
	sourceTables = slices.Clone(original)
	i := slices.IndexFunc(sourceTables, func(t table) bool { return t.name == tableRaids })
	sourceTables[i].references = []reference{{column: colID, target: tableQuests}}

	assertRejected(t, testMasterDir, []string{"raids.csv:2:id: quests に id が 2 の行がない"})
}
