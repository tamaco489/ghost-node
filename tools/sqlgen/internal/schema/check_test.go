package schema_test

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/source"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func Test1行で分かる条件の誤り(t *testing.T) {
	testutil.RunInvalidCases(t, readError, map[string]testutil.InvalidCase{
		"items の category が知らない値": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "material,1,99", New: "tool,1,99"}},
			Want:  []string{"items.csv:6:category: weapon、armor、material、consumable のどれでもない: tool"},
		},
		"items の rarity が 0": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "weapon,1,", New: "weapon,0,"}},
			Want:  []string{"items.csv:3:rarity: 1〜5 ではない: 0"},
		},
		"items の rarity が 6": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "armor,5,", New: "armor,6,"}},
			Want:  []string{"items.csv:4:rarity: 1〜5 ではない: 6"},
		},
		"items の max_stack が 0": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "material,1,99", New: "material,1,0"}},
			Want:  []string{"items.csv:6:max_stack: 1 以上ではない: 0"},
		},
		"consumable の stamina_recovery が空欄": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "consumable,1,99,1", New: "consumable,1,99,"}},
			Want:  []string{"items.csv:7:stamina_recovery: category が consumable のときだけ値を書き、ほかは空欄にする: 空欄"},
		},
		"consumable の stamina_recovery が 0": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "consumable,1,99,1", New: "consumable,1,99,0"}},
			Want:  []string{"items.csv:7:stamina_recovery: 1 以上ではない: 0"},
		},
		"consumable 以外の stamina_recovery に値がある": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "material,1,99,", New: "material,1,99,5"}},
			Want:  []string{"items.csv:6:stamina_recovery: category が consumable のときだけ値を書き、ほかは空欄にする: 5"},
		},
		"武器の max_stack が 2": {
			Edits: []testutil.Edit{
				{File: "items.csv", Old: "20,水薬", New: "3,銅の剣,weapon,1,2,\n20,水薬"},
			},
			Want: []string{"items.csv:7:max_stack: 武器と防具では 1 にする: 2"},
		},
		"防具の max_stack が 2": {
			Edits: []testutil.Edit{
				{File: "items.csv", Old: "20,水薬", New: "3,銅の盾,armor,1,2,\n20,水薬"},
			},
			Want: []string{"items.csv:7:max_stack: 武器と防具では 1 にする: 2"},
		},
		"quests の stamina_cost が 0": {
			Edits: []testutil.Edit{{File: "quests.csv", Old: "森,1", New: "森,0"}},
			Want:  []string{"quests.csv:2:stamina_cost: 1 以上ではない: 0"},
		},
		"quest_drops の probability が負": {
			Edits: []testutil.Edit{{File: "quest_drops.csv", Old: "1,11,0,", New: "1,11,-1,"}},
			Want:  []string{"quest_drops.csv:2:probability: 0〜10000 ではない: -1"},
		},
		"quest_drops の probability が 10001": {
			Edits: []testutil.Edit{{File: "quest_drops.csv", Old: "10000", New: "10001"}},
			Want:  []string{"quest_drops.csv:3:probability: 0〜10000 ではない: 10001"},
		},
		"quest_drops の min_quantity が 0": {
			Edits: []testutil.Edit{{File: "quest_drops.csv", Old: "10000,1,3", New: "10000,0,3"}},
			Want:  []string{"quest_drops.csv:3:min_quantity: 1 以上ではない: 0"},
		},
		"quest_drops の min_quantity が max_quantity より大きい": {
			Edits: []testutil.Edit{{File: "quest_drops.csv", Old: "10000,1,3", New: "10000,4,3"}},
			Want:  []string{"quest_drops.csv:3:max_quantity: min_quantity より小さい: 3"},
		},
		"recipes の coins_cost が負": {
			Edits: []testutil.Edit{{File: "recipes.csv", Old: "1,1,0,0", New: "1,1,-1,0"}},
			Want:  []string{"recipes.csv:2:coins_cost: 0 以上ではない: -1"},
		},
		"recipes の success_rate が負": {
			Edits: []testutil.Edit{{File: "recipes.csv", Old: "1,1,0,0", New: "1,1,0,-1"}},
			Want:  []string{"recipes.csv:2:success_rate: 0〜10000 ではない: -1"},
		},
		"recipes の success_rate が 10001": {
			Edits: []testutil.Edit{{File: "recipes.csv", Old: "10000", New: "10001"}},
			Want:  []string{"recipes.csv:3:success_rate: 0〜10000 ではない: 10001"},
		},
		"recipe_materials の quantity が 0": {
			Edits: []testutil.Edit{{File: "recipe_materials.csv", Old: "2,11,1", New: "2,11,0"}},
			Want:  []string{"recipe_materials.csv:2:quantity: 1 以上ではない: 0"},
		},
		"gachas の終了が開始と同じ": {
			Edits: []testutil.Edit{{File: "gachas.csv", Old: "2000-12-31T23:59:59Z", New: testutil.Start}},
			Want:  []string{"gachas.csv:3:ends_at: starts_at より後ではない: 2000-01-01 00:00:00 +0000 UTC"},
		},
		"gachas の price_single が負": {
			Edits: []testutil.Edit{{File: "gachas.csv", Old: "300,3000", New: "-1,3000"}},
			Want:  []string{"gachas.csv:3:price_single: 0 以上ではない: -1"},
		},
		"gachas の price_ten が負": {
			Edits: []testutil.Edit{{File: "gachas.csv", Old: "300,3000", New: "300,-1"}},
			Want:  []string{"gachas.csv:3:price_ten: 0 以上ではない: -1"},
		},
		"gacha_items の probability が範囲の外": {
			Edits: []testutil.Edit{{File: "gacha_items.csv", Old: "1,1,4000\n1,2,6000", New: "1,1,-1\n1,2,10001"}},
			Want: []string{
				"gacha_items.csv:2:probability: 0〜10000 ではない: -1",
				"gacha_items.csv:3:probability: 0〜10000 ではない: 10001",
			},
		},
		"login_bonus_rewards の day が 0": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "1,coins", New: "0,coins"}},
			Want:  []string{"login_bonus_rewards.csv:2:day: 1〜7 ではない: 0"},
		},
		"login_bonus_rewards の day が 8": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "7,free_gems", New: "8,free_gems"}},
			Want:  []string{"login_bonus_rewards.csv:8:day: 1〜7 ではない: 8"},
		},
		"login_bonus_rewards の reward_type が知らない値": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "coins", New: "paid_gems"}},
			Want:  []string{"login_bonus_rewards.csv:2:reward_type: item、free_gems、coins のどれでもない: paid_gems"},
		},
		"login_bonus_rewards の item なのに item_id が空欄": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "item,20", New: "item,"}},
			Want:  []string{"login_bonus_rewards.csv:3:item_id: reward_type が item のときだけ値を書き、ほかは空欄にする: 空欄"},
		},
		"login_bonus_rewards の coins なのに item_id がある": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "coins,", New: "coins,20"}},
			Want:  []string{"login_bonus_rewards.csv:2:item_id: reward_type が item のときだけ値を書き、ほかは空欄にする: 20"},
		},
		"login_bonus_rewards の quantity が 0": {
			Edits: []testutil.Edit{{File: "login_bonus_rewards.csv", Old: "coins,,1", New: "coins,,0"}},
			Want:  []string{"login_bonus_rewards.csv:2:quantity: 1 以上ではない: 0"},
		},
		"products の id に : がある": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2", New: "gems:2"}},
			Want:  []string{`products.csv:2:id: ":" を含む: gems:2`},
		},
		"products の paid_gems が 0": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2,2", New: "gems_2,0"}},
			Want:  []string{"products.csv:2:paid_gems: 1 以上ではない: 0"},
		},
		"limited_items の price_paid_gems が負": {
			Edits: []testutil.Edit{{File: "limited_items.csv", Old: "1,1,0,0", New: "1,1,-1,0"}},
			Want:  []string{"limited_items.csv:2:price_paid_gems: 0 以上ではない: -1"},
		},
		"limited_items の stock_total が負": {
			Edits: []testutil.Edit{{File: "limited_items.csv", Old: "1,1,0,0", New: "1,1,0,-1"}},
			Want:  []string{"limited_items.csv:2:stock_total: 0 以上ではない: -1"},
		},
		"limited_items の終了が開始と同じ": {
			Edits: []testutil.Edit{{File: "limited_items.csv", Old: testutil.End, New: testutil.Start}},
			Want:  []string{"limited_items.csv:2:sale_ends_at: sale_starts_at より後ではない: 2000-01-01 00:00:00 +0000 UTC"},
		},
		"events の type が知らない値": {
			Edits: []testutil.Edit{{File: "events.csv", Old: "raid", New: "party"}},
			Want:  []string{"events.csv:3:type: ranking、raid、limited_sale のどれでもない: party"},
		},
		"events の終了が開始と同じ": {
			Edits: []testutil.Edit{{File: "events.csv", Old: "raid," + testutil.Start + "," + testutil.End, New: "raid," + testutil.Start + "," + testutil.Start}},
			Want:  []string{"events.csv:3:ends_at: starts_at より後ではない: 2000-01-01 00:00:00 +0000 UTC"},
		},
	})
}

func Test主キーの重複(t *testing.T) {
	testutil.RunInvalidCases(t, readError, map[string]testutil.InvalidCase{
		"整数の主キー": {
			Edits: []testutil.Edit{{File: "events.csv", Old: "2,影", New: "1,影"}},
			Want:  []string{"events.csv:3:id: 主キー (1) が 2 行目と重複している"},
		},
		"文字列の主キー": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_10", New: "gems_2"}},
			Want:  []string{"products.csv:3:id: 主キー (gems_2) が 2 行目と重複している"},
		},
		"2 列の主キー": {
			Edits: []testutil.Edit{{File: "quest_drops.csv", Old: "1,11,", New: "1,10,"}},
			Want:  []string{"quest_drops.csv:3:quest_id: 主キー (1,10) が 2 行目と重複している"},
		},
	})
}

// 列に付けた型が、表の定義と合っていることを確かめる。
func Test列の型の誤り(t *testing.T) {
	testutil.RunInvalidCases(t, readError, map[string]testutil.InvalidCase{
		"smallint に入らない": {
			Edits: []testutil.Edit{{File: "items.csv", Old: "weapon,1,", New: "weapon,32768,"}},
			Want:  []string{`items.csv:3:rarity: smallint の整数ではない: strconv.ParseInt: parsing "32768": value out of range`},
		},
		"int に入らない": {
			Edits: []testutil.Edit{{File: "quests.csv", Old: "森,1", New: "森,2147483648"}},
			Want:  []string{`quests.csv:2:stamina_cost: int の整数ではない: strconv.ParseInt: parsing "2147483648": value out of range`},
		},
		"bigint に入らない": {
			Edits: []testutil.Edit{{File: "products.csv", Old: "gems_2,2", New: "gems_2,9223372036854775808"}},
			Want:  []string{`products.csv:2:paid_gems: bigint の整数ではない: strconv.ParseInt: parsing "9223372036854775808": value out of range`},
		},
		"日時に時差がない": {
			Edits: []testutil.Edit{{File: "notices.csv", Old: "2026-01-01T00:00:00Z", New: "2026-01-01T00:00:00"}},
			Want:  []string{`notices.csv:2:published_at: 時差付きの RFC 3339 の日時 (小数は 6 桁まで) ではない: "2026-01-01T00:00:00"`},
		},
	})
}

// readError は、dir の CSV を読み、誤りを返す。
func readError(dir string) error {
	_, _, err := source.Read(dir)
	return err
}
