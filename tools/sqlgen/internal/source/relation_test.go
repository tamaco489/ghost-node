package source

import (
	"slices"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func Test参照先がない(t *testing.T) {
	testutil.RunInvalidCases(t, readError, map[string]testutil.InvalidCase{
		"quest_drops のクエスト": {
			Edits: []testutil.Edit{{File: "quest_drops.csv", Old: "1,11,", New: "9,11,"}},
			Want:  []string{"quest_drops.csv:2:quest_id: quests に id が 9 の行がない"},
		},
		"quest_drops のアイテム": {
			Edits: []testutil.Edit{{File: "quest_drops.csv", Old: "1,11,", New: "1,99,"}},
			Want:  []string{"quest_drops.csv:2:item_id: items に id が 99 の行がない"},
		},
		"recipes のアイテム": {
			Edits: []testutil.Edit{{File: "recipes.csv", Old: "2,2,", New: "2,99,"}},
			Want:  []string{"recipes.csv:3:output_item_id: items に id が 99 の行がない"},
		},
		"recipe_materials のレシピ": {
			Edits: []testutil.Edit{{File: "recipe_materials.csv", Old: "2,11,1", New: "2,11,1\n9,11,1"}},
			Want:  []string{"recipe_materials.csv:3:recipe_id: recipes に id が 9 の行がない"},
		},
		"recipe_materials のアイテム": {
			Edits: []testutil.Edit{{File: "recipe_materials.csv", Old: "2,11,1", New: "2,99,1"}},
			Want:  []string{"recipe_materials.csv:2:item_id: items に id が 99 の行がない"},
		},
		"gacha_items のガチャ": {
			Edits: []testutil.Edit{{File: "gacha_items.csv", Old: "2,1,10000", New: "2,1,10000\n9,1,10000"}},
			Want:  []string{"gacha_items.csv:5:gacha_id: gachas に id が 9 の行がない"},
		},
		"gacha_items のアイテム": {
			Edits: []testutil.Edit{{File: "gacha_items.csv", Old: "2,1,10000", New: "2,99,10000"}},
			Want:  []string{"gacha_items.csv:4:item_id: items に id が 99 の行がない"},
		},
		"login_bonus_rewards のアイテム": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "item,20", New: "item,99"}},
			Want:  []string{"login_bonus_rewards.csv:3:item_id: items に id が 99 の行がない"},
		},
		"limited_items のアイテム": {
			Edits: []testutil.Edit{{File: "limited_items.csv", Old: "1,1,0,0", New: "1,99,0,0"}},
			Want:  []string{"limited_items.csv:2:item_id: items に id が 99 の行がない"},
		},
	})
}

func Test複数の表で分かる条件の誤り(t *testing.T) {
	testutil.RunInvalidCases(t, readError, map[string]testutil.InvalidCase{
		"素材のないレシピ": {
			Edits: []testutil.Edit{
				{File: "recipe_materials.csv", Old: "2,11,1\n", New: ""},
				{File: "recipe_materials.csv", Old: "2,10,3\n", New: ""},
			},
			Want: []string{"recipes.csv:3:id: 素材が recipe_materials に 1 つもない: 2"},
		},
		"中身のないガチャ": {
			Edits: []testutil.Edit{{File: "gacha_items.csv", Old: "2,1,10000\n", New: ""}},
			Want:  []string{"gachas.csv:3:id: 中身が gacha_items に 1 つもない: 2"},
		},
		"確率の合計が 9999": {
			Edits: []testutil.Edit{{File: "gacha_items.csv", Old: "4000", New: "3999"}},
			Want:  []string{"gachas.csv:2:id: ガチャ 1 の確率の合計が 10000 ではない: 9999"},
		},
		"確率の合計が 10001": {
			Edits: []testutil.Edit{{File: "gacha_items.csv", Old: "4000", New: "4001"}},
			Want:  []string{"gachas.csv:2:id: ガチャ 1 の確率の合計が 10000 ではない: 10001"},
		},
		"確率を読めないガチャは合計を確かめない": {
			Edits: []testutil.Edit{{File: "gacha_items.csv", Old: "4000", New: ""}},
			Want:  []string{"gacha_items.csv:2:probability: 空欄にできない"},
		},
		"ログインボーナスの途中の日の行がない": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "3,free_gems,,100\n", New: ""}},
			Want:  []string{"login_bonus_rewards.csv: day が 3 の行がない"},
		},
		"ログインボーナスの最初の日の行がない": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "1,coins,,1\n", New: ""}},
			Want:  []string{"login_bonus_rewards.csv: day が 1 の行がない"},
		},
		"ログインボーナスの 2 つの日の行がない": {
			Edits: []testutil.Edit{
				{File: "login_bonus_rewards.csv", Old: "3,free_gems,,100\n", New: ""},
				{File: "login_bonus_rewards.csv", Old: "5,free_gems,,200\n", New: ""},
			},
			Want: []string{
				"login_bonus_rewards.csv: day が 3 の行がない",
				"login_bonus_rewards.csv: day が 5 の行がない",
			},
		},
		"day を読めない行があれば、ログインボーナスの欠けを確かめない": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "3,free_gems,,100", New: ",free_gems,,100"}},
			Want:  []string{"login_bonus_rewards.csv:4:day: 空欄にできない"},
		},
		"限定アイテムの max_stack が 1 ではない": {
			Edits: []testutil.Edit{{File: "limited_items.csv", Old: "1,1,0,0", New: "1,20,0,0"}},
			Want:  []string{"limited_items.csv:2:item_id: アイテム 20 の max_stack が 1 ではない: 99"},
		},
		"ガチャの中身の max_stack が 1 ではない": {
			Edits: []testutil.Edit{{File: "gacha_items.csv", Old: "2,1,10000", New: "2,20,10000"}},
			Want:  []string{"gacha_items.csv:4:item_id: アイテム 20 の max_stack が 1 ではない: 99"},
		},
		"レシピ 1 の素材の max_stack が 20 回分に足りない": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "material,1,200", New: "material,1,199"}},
			Want:  []string{"recipe_materials.csv:3:quantity: アイテム 10 の max_stack が、20 回分の 200 より小さい: 199"},
		},
		"読めない表があっても、ほかの表の誤りを返す": {
			Edits: []testutil.Edit{
				{File: "items.csv", Old: "id,name", New: "name,id"},
				{File: "quest_drops.csv", Old: "1,11,", New: "9,11,"},
			},
			Want: []string{
				`items.csv:1: ヘッダーが "id,name,category,rarity,max_stack,stamina_recovery" ではない: "name,id,category,rarity,max_stack,stamina_recovery"`,
				"quest_drops.csv:2:quest_id: quests に id が 9 の行がない",
			},
		},
	})
}

// 今の共有の表に参照はないので、参照のある定義に差し替えて確かめる。
func Test共有の表の参照先も確かめる(t *testing.T) {
	original := schema.SourceTables
	t.Cleanup(func() { schema.SourceTables = original })
	schema.SourceTables = slices.Clone(original)
	i := slices.IndexFunc(schema.SourceTables, func(t schema.Table) bool { return t.Name == schema.TableRaids })
	schema.SourceTables[i].References = []schema.Reference{{Column: schema.ColID, Target: schema.TableQuests}}

	testutil.AssertRejected(t, readError, testutil.MasterDir, []string{"raids.csv:2:id: quests に id が 2 の行がない"})
}
