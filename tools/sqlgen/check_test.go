package main

import "testing"

const (
	testStart = "2000-01-01T00:00:00Z"
	testEnd   = "2099-12-31T23:59:59Z"
)

func Test1行で分かる条件の誤り(t *testing.T) {
	runInvalidCases(t, map[string]invalidCase{
		"items の category が知らない値": {
			edits: []edit{{"items.csv", "material,1,99", "tool,1,99"}},
			want:  []string{"items.csv:6:category: weapon、armor、material、consumable のどれでもない: tool"},
		},
		"items の rarity が 0": {
			edits: []edit{{"items.csv", "weapon,1,", "weapon,0,"}},
			want:  []string{"items.csv:3:rarity: 1〜5 ではない: 0"},
		},
		"items の rarity が 6": {
			edits: []edit{{"items.csv", "armor,5,", "armor,6,"}},
			want:  []string{"items.csv:4:rarity: 1〜5 ではない: 6"},
		},
		"items の max_stack が 0": {
			edits: []edit{{"items.csv", "material,1,99", "material,1,0"}},
			want:  []string{"items.csv:6:max_stack: 1 以上ではない: 0"},
		},
		"consumable の stamina_recovery が空欄": {
			edits: []edit{{"items.csv", "consumable,1,99,1", "consumable,1,99,"}},
			want:  []string{"items.csv:7:stamina_recovery: category が consumable のときだけ値を書き、ほかは空欄にする: 空欄"},
		},
		"consumable の stamina_recovery が 0": {
			edits: []edit{{"items.csv", "consumable,1,99,1", "consumable,1,99,0"}},
			want:  []string{"items.csv:7:stamina_recovery: 1 以上ではない: 0"},
		},
		"consumable 以外の stamina_recovery に値がある": {
			edits: []edit{{"items.csv", "material,1,99,", "material,1,99,5"}},
			want:  []string{"items.csv:6:stamina_recovery: category が consumable のときだけ値を書き、ほかは空欄にする: 5"},
		},
		"武器の max_stack が 2": {
			edits: []edit{
				{"items.csv", "20,水薬", "3,銅の剣,weapon,1,2,\n20,水薬"},
			},
			want: []string{"items.csv:7:max_stack: 武器と防具では 1 にする: 2"},
		},
		"防具の max_stack が 2": {
			edits: []edit{
				{"items.csv", "20,水薬", "3,銅の盾,armor,1,2,\n20,水薬"},
			},
			want: []string{"items.csv:7:max_stack: 武器と防具では 1 にする: 2"},
		},
		"quests の stamina_cost が 0": {
			edits: []edit{{"quests.csv", "森,1", "森,0"}},
			want:  []string{"quests.csv:2:stamina_cost: 1 以上ではない: 0"},
		},
		"quest_drops の probability が負": {
			edits: []edit{{"quest_drops.csv", "1,11,0,", "1,11,-1,"}},
			want:  []string{"quest_drops.csv:2:probability: 0〜10000 ではない: -1"},
		},
		"quest_drops の probability が 10001": {
			edits: []edit{{"quest_drops.csv", "10000", "10001"}},
			want:  []string{"quest_drops.csv:3:probability: 0〜10000 ではない: 10001"},
		},
		"quest_drops の min_quantity が 0": {
			edits: []edit{{"quest_drops.csv", "10000,1,3", "10000,0,3"}},
			want:  []string{"quest_drops.csv:3:min_quantity: 1 以上ではない: 0"},
		},
		"quest_drops の min_quantity が max_quantity より大きい": {
			edits: []edit{{"quest_drops.csv", "10000,1,3", "10000,4,3"}},
			want:  []string{"quest_drops.csv:3:max_quantity: min_quantity より小さい: 3"},
		},
		"recipes の coins_cost が負": {
			edits: []edit{{"recipes.csv", "1,1,0,0", "1,1,-1,0"}},
			want:  []string{"recipes.csv:2:coins_cost: 0 以上ではない: -1"},
		},
		"recipes の success_rate が負": {
			edits: []edit{{"recipes.csv", "1,1,0,0", "1,1,0,-1"}},
			want:  []string{"recipes.csv:2:success_rate: 0〜10000 ではない: -1"},
		},
		"recipes の success_rate が 10001": {
			edits: []edit{{"recipes.csv", "10000", "10001"}},
			want:  []string{"recipes.csv:3:success_rate: 0〜10000 ではない: 10001"},
		},
		"recipe_materials の quantity が 0": {
			edits: []edit{{"recipe_materials.csv", "2,11,1", "2,11,0"}},
			want:  []string{"recipe_materials.csv:2:quantity: 1 以上ではない: 0"},
		},
		"gachas の終了が開始と同じ": {
			edits: []edit{{"gachas.csv", "2000-12-31T23:59:59Z", testStart}},
			want:  []string{"gachas.csv:3:ends_at: starts_at より後ではない: 2000-01-01 00:00:00 +0000 UTC"},
		},
		"gachas の price_single が負": {
			edits: []edit{{"gachas.csv", "300,3000", "-1,3000"}},
			want:  []string{"gachas.csv:3:price_single: 0 以上ではない: -1"},
		},
		"gachas の price_ten が負": {
			edits: []edit{{"gachas.csv", "300,3000", "300,-1"}},
			want:  []string{"gachas.csv:3:price_ten: 0 以上ではない: -1"},
		},
		"gacha_items の probability が範囲の外": {
			edits: []edit{{"gacha_items.csv", "1,1,4000\n1,2,6000", "1,1,-1\n1,2,10001"}},
			want: []string{
				"gacha_items.csv:2:probability: 0〜10000 ではない: -1",
				"gacha_items.csv:3:probability: 0〜10000 ではない: 10001",
			},
		},
		"login_bonus_rewards の day が 0": {
			edits: []edit{{"login_bonus_rewards.csv", "1,coins", "0,coins"}},
			want:  []string{"login_bonus_rewards.csv:2:day: 1〜7 ではない: 0"},
		},
		"login_bonus_rewards の day が 8": {
			edits: []edit{{"login_bonus_rewards.csv", "7,free_gems", "8,free_gems"}},
			want:  []string{"login_bonus_rewards.csv:4:day: 1〜7 ではない: 8"},
		},
		"login_bonus_rewards の reward_type が知らない値": {
			edits: []edit{{"login_bonus_rewards.csv", "coins", "paid_gems"}},
			want:  []string{"login_bonus_rewards.csv:2:reward_type: item、free_gems、coins のどれでもない: paid_gems"},
		},
		"login_bonus_rewards の item なのに item_id が空欄": {
			edits: []edit{{"login_bonus_rewards.csv", "item,20", "item,"}},
			want:  []string{"login_bonus_rewards.csv:3:item_id: reward_type が item のときだけ値を書き、ほかは空欄にする: 空欄"},
		},
		"login_bonus_rewards の coins なのに item_id がある": {
			edits: []edit{{"login_bonus_rewards.csv", "coins,", "coins,20"}},
			want:  []string{"login_bonus_rewards.csv:2:item_id: reward_type が item のときだけ値を書き、ほかは空欄にする: 20"},
		},
		"login_bonus_rewards の quantity が 0": {
			edits: []edit{{"login_bonus_rewards.csv", "coins,,1", "coins,,0"}},
			want:  []string{"login_bonus_rewards.csv:2:quantity: 1 以上ではない: 0"},
		},
		"products の id に : がある": {
			edits: []edit{{"products.csv", "gems_2", "gems:2"}},
			want:  []string{`products.csv:2:id: ":" を含む: gems:2`},
		},
		"products の paid_gems が 0": {
			edits: []edit{{"products.csv", "gems_2,2", "gems_2,0"}},
			want:  []string{"products.csv:2:paid_gems: 1 以上ではない: 0"},
		},
		"limited_items の price_paid_gems が負": {
			edits: []edit{{"limited_items.csv", "1,1,0,0", "1,1,-1,0"}},
			want:  []string{"limited_items.csv:2:price_paid_gems: 0 以上ではない: -1"},
		},
		"limited_items の stock_total が負": {
			edits: []edit{{"limited_items.csv", "1,1,0,0", "1,1,0,-1"}},
			want:  []string{"limited_items.csv:2:stock_total: 0 以上ではない: -1"},
		},
		"limited_items の終了が開始と同じ": {
			edits: []edit{{"limited_items.csv", testEnd, testStart}},
			want:  []string{"limited_items.csv:2:sale_ends_at: sale_starts_at より後ではない: 2000-01-01 00:00:00 +0000 UTC"},
		},
		"events の type が知らない値": {
			edits: []edit{{"events.csv", "raid", "party"}},
			want:  []string{"events.csv:3:type: ranking、raid、limited_sale のどれでもない: party"},
		},
		"events の終了が開始と同じ": {
			edits: []edit{{"events.csv", "raid," + testStart + "," + testEnd, "raid," + testStart + "," + testStart}},
			want:  []string{"events.csv:3:ends_at: starts_at より後ではない: 2000-01-01 00:00:00 +0000 UTC"},
		},
	})
}

func Test主キーの重複(t *testing.T) {
	runInvalidCases(t, map[string]invalidCase{
		"整数の主キー": {
			edits: []edit{{"events.csv", "2,影", "1,影"}},
			want:  []string{"events.csv:3:id: 主キー (1) が 2 行目と重複している"},
		},
		"文字列の主キー": {
			edits: []edit{{"products.csv", "gems_10", "gems_2"}},
			want:  []string{"products.csv:3:id: 主キー (gems_2) が 2 行目と重複している"},
		},
		"2 列の主キー": {
			edits: []edit{{"quest_drops.csv", "1,11,", "1,10,"}},
			want:  []string{"quest_drops.csv:3:quest_id: 主キー (1,10) が 2 行目と重複している"},
		},
	})
}
