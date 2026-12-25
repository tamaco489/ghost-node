package main

import "slices"

// table は、DB の表の形と、CSV から読む表 (マスターと共有の表) ならその CSV の形と、1 つの表の中で確かめる条件。
type table struct {
	name       string
	columns    []column
	key        []string // 主キー。この順に並べて出力する
	checks     []check
	references []reference
}

type column struct {
	name     string
	parse    parser
	nullable bool // true の列だけ、空欄を NULL とする。ほかの列の空欄は誤りにする
}

// reference は、column の値が、target の id にあることを求める。
type reference struct {
	column string
	target string
}

func (t table) fileName() string {
	return t.name + ".csv"
}

func (t table) columnNames() []string {
	names := make([]string, 0, len(t.columns))
	for _, c := range t.columns {
		names = append(names, c.name)
	}
	return names
}

// columnsOf は、CSV から読まない表の列を、名前だけで作る。
func columnsOf(names ...string) []column {
	columns := make([]column, 0, len(names))
	for _, name := range names {
		columns = append(columns, column{name: name})
	}
	return columns
}

// sourceTables は、CSV から読むすべての表。
var sourceTables = slices.Concat(masterTables, sharedTables)

// masterTables は、マスターのすべての表。列の順番と条件は db/schema/master.sql と同じにする。
// 出力もこの順番になる。
var masterTables = []table{
	{
		name: tableItems,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colName, parse: parseText},
			{name: colCategory, parse: parseText},
			{name: colRarity, parse: parseSmallint},
			{name: colMaxStack, parse: parseInt},
			// NULL は、回復に使えないことを表す
			{name: colStaminaRecovery, parse: parseInt, nullable: true},
		},
		key: []string{colID},
		checks: []check{
			oneOf(colCategory, categoryWeapon, categoryArmor, categoryMaterial, categoryConsumable),
			between(colRarity, 1, 5),
			atLeast(colMaxStack, 1),
			atLeast(colStaminaRecovery, 1),
			valueOnlyWhen(colStaminaRecovery, colCategory, categoryConsumable),
			equipmentNotStackable,
		},
	},
	{
		name: tableQuests,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colName, parse: parseText},
			{name: colStaminaCost, parse: parseInt},
		},
		key:    []string{colID},
		checks: []check{atLeast(colStaminaCost, 1)},
	},
	{
		name: tableQuestDrops,
		columns: []column{
			{name: colQuestID, parse: parseBigint},
			{name: colItemID, parse: parseBigint},
			{name: colProbability, parse: parseInt},
			{name: colMinQuantity, parse: parseInt},
			{name: colMaxQuantity, parse: parseInt},
		},
		key: []string{colQuestID, colItemID},
		checks: []check{
			between(colProbability, 0, probabilityTotal),
			atLeast(colMinQuantity, 1),
			notLess(colMaxQuantity, colMinQuantity),
		},
		references: []reference{
			{column: colQuestID, target: tableQuests},
			{column: colItemID, target: tableItems},
		},
	},
	{
		name: tableRecipes,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colOutputItemID, parse: parseBigint},
			{name: colCoinsCost, parse: parseBigint},
			{name: colSuccessRate, parse: parseInt},
		},
		key: []string{colID},
		checks: []check{
			atLeast(colCoinsCost, 0),
			between(colSuccessRate, 0, probabilityTotal),
		},
		references: []reference{{column: colOutputItemID, target: tableItems}},
	},
	{
		name: tableRecipeMaterials,
		columns: []column{
			{name: colRecipeID, parse: parseBigint},
			{name: colItemID, parse: parseBigint},
			{name: colQuantity, parse: parseInt},
		},
		key:    []string{colRecipeID, colItemID},
		checks: []check{atLeast(colQuantity, 1)},
		references: []reference{
			{column: colRecipeID, target: tableRecipes},
			{column: colItemID, target: tableItems},
		},
	},
	{
		name: tableGachas,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colStartsAt, parse: parseTimestamp},
			{name: colEndsAt, parse: parseTimestamp},
			{name: colPriceSingle, parse: parseBigint},
			{name: colPriceTen, parse: parseBigint},
		},
		key: []string{colID},
		checks: []check{
			after(colEndsAt, colStartsAt),
			atLeast(colPriceSingle, 0),
			atLeast(colPriceTen, 0),
		},
	},
	{
		name: tableGachaItems,
		columns: []column{
			{name: colGachaID, parse: parseBigint},
			{name: colItemID, parse: parseBigint},
			{name: colProbability, parse: parseInt},
		},
		key:    []string{colGachaID, colItemID},
		checks: []check{between(colProbability, 0, probabilityTotal)},
		references: []reference{
			{column: colGachaID, target: tableGachas},
			{column: colItemID, target: tableItems},
		},
	},
	{
		name: tableLoginBonusRewards,
		columns: []column{
			{name: colDay, parse: parseInt},
			{name: colRewardType, parse: parseText},
			// NULL は、報酬がアイテムではないことを表す
			{name: colItemID, parse: parseBigint, nullable: true},
			{name: colQuantity, parse: parseInt},
		},
		key: []string{colDay},
		checks: []check{
			between(colDay, loginBonusFirstDay, loginBonusLastDay),
			oneOf(colRewardType, rewardItem, rewardFreeGems, rewardCoins),
			valueOnlyWhen(colItemID, colRewardType, rewardItem),
			atLeast(colQuantity, 1),
		},
		references: []reference{{column: colItemID, target: tableItems}},
	},
	{
		name: tableProducts,
		columns: []column{
			{name: colID, parse: parseText},
			{name: colPaidGems, parse: parseBigint},
		},
		key: []string{colID},
		checks: []check{
			without(colID, ":"),
			atLeast(colPaidGems, 1),
		},
	},
	{
		name: tableLimitedItems,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colItemID, parse: parseBigint},
			{name: colPricePaidGems, parse: parseBigint},
			{name: colStockTotal, parse: parseInt},
			{name: colSaleStartsAt, parse: parseTimestamp},
			{name: colSaleEndsAt, parse: parseTimestamp},
		},
		key: []string{colID},
		checks: []check{
			atLeast(colPricePaidGems, 0),
			atLeast(colStockTotal, 0),
			after(colSaleEndsAt, colSaleStartsAt),
		},
		references: []reference{{column: colItemID, target: tableItems}},
	},
	{
		name: tableNotices,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colTitle, parse: parseText},
			{name: colBody, parse: parseText},
			{name: colPublishedAt, parse: parseTimestamp},
		},
		key: []string{colID},
	},
	{
		name: tableEvents,
		columns: []column{
			{name: colID, parse: parseBigint},
			{name: colName, parse: parseText},
			{name: colType, parse: parseText},
			{name: colStartsAt, parse: parseTimestamp},
			{name: colEndsAt, parse: parseTimestamp},
		},
		key: []string{colID},
		checks: []check{
			oneOf(colType, eventRanking, eventRaid, eventLimitedSale),
			after(colEndsAt, colStartsAt),
		},
	},
}
