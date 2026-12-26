package schema

import (
	"slices"
)

// Table は、DB の表の形と、CSV から読む表 (マスターと共有の表) ならその CSV の形と、1 つの表の中で確かめる条件。
type Table struct {
	Name       string
	Columns    []Column
	Key        []string // 主キー。この順に並べて出力する
	checks     []check
	References []Reference
}

// Column は、表の 1 つの列。
type Column struct {
	Name     string
	Parse    Parser
	Nullable bool // true の列だけ、空欄を NULL とする。ほかの列の空欄は誤りにする
}

// Reference は、Column の値が、Target の表の id にあることを求める。
type Reference struct {
	Column string
	Target string
}

// FileName は、表の CSV のファイル名を返す。
func (t Table) FileName() string {
	return t.Name + ".csv"
}

// ColumnNames は、列の名前を、定義の順に返す。
func (t Table) ColumnNames() []string {
	names := make([]string, 0, len(t.Columns))
	for _, c := range t.Columns {
		names = append(names, c.Name)
	}
	return names
}

// ColumnsOf は、CSV から読まない表の列を、名前だけで作る。
func ColumnsOf(names ...string) []Column {
	columns := make([]Column, 0, len(names))
	for _, name := range names {
		columns = append(columns, Column{Name: name})
	}
	return columns
}

// SourceTables は、CSV から読むすべての表。
var SourceTables = slices.Concat(MasterTables, SharedTables)

// MasterTables は、マスターのすべての表。列の順番と条件は db/schema/master.sql と同じにする。
// 出力もこの順番になる。
var MasterTables = []Table{
	{
		Name: TableItems,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: ColName, Parse: parseText},
			{Name: colCategory, Parse: parseText},
			{Name: colRarity, Parse: parseSmallint},
			{Name: ColMaxStack, Parse: parseInt},
			// NULL は、回復に使えないことを表す
			{Name: colStaminaRecovery, Parse: parseInt, Nullable: true},
		},
		Key: []string{ColID},
		checks: []check{
			oneOf(colCategory, categoryWeapon, categoryArmor, categoryMaterial, categoryConsumable),
			between(colRarity, 1, 5),
			atLeast(ColMaxStack, 1),
			atLeast(colStaminaRecovery, 1),
			valueOnlyWhen(colStaminaRecovery, colCategory, categoryConsumable),
			equipmentNotStackable,
		},
	},
	{
		Name: TableQuests,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: ColName, Parse: parseText},
			{Name: colStaminaCost, Parse: parseInt},
		},
		Key:    []string{ColID},
		checks: []check{atLeast(colStaminaCost, 1)},
	},
	{
		Name: tableQuestDrops,
		Columns: []Column{
			{Name: ColQuestID, Parse: parseBigint},
			{Name: ColItemID, Parse: parseBigint},
			{Name: ColProbability, Parse: parseInt},
			{Name: colMinQuantity, Parse: parseInt},
			{Name: colMaxQuantity, Parse: parseInt},
		},
		Key: []string{ColQuestID, ColItemID},
		checks: []check{
			between(ColProbability, 0, ProbabilityTotal),
			atLeast(colMinQuantity, 1),
			notLess(colMaxQuantity, colMinQuantity),
		},
		References: []Reference{
			{Column: ColQuestID, Target: TableQuests},
			{Column: ColItemID, Target: TableItems},
		},
	},
	{
		Name: TableRecipes,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: colOutputItemID, Parse: parseBigint},
			{Name: colCoinsCost, Parse: parseBigint},
			{Name: colSuccessRate, Parse: parseInt},
		},
		Key: []string{ColID},
		checks: []check{
			atLeast(colCoinsCost, 0),
			between(colSuccessRate, 0, ProbabilityTotal),
		},
		References: []Reference{{Column: colOutputItemID, Target: TableItems}},
	},
	{
		Name: TableRecipeMaterials,
		Columns: []Column{
			{Name: ColRecipeID, Parse: parseBigint},
			{Name: ColItemID, Parse: parseBigint},
			{Name: ColQuantity, Parse: parseInt},
		},
		Key:    []string{ColRecipeID, ColItemID},
		checks: []check{atLeast(ColQuantity, 1)},
		References: []Reference{
			{Column: ColRecipeID, Target: TableRecipes},
			{Column: ColItemID, Target: TableItems},
		},
	},
	{
		Name: TableGachas,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: ColStartsAt, Parse: parseTimestamp},
			{Name: ColEndsAt, Parse: parseTimestamp},
			{Name: colPriceSingle, Parse: parseBigint},
			{Name: colPriceTen, Parse: parseBigint},
		},
		Key: []string{ColID},
		checks: []check{
			after(ColEndsAt, ColStartsAt),
			atLeast(colPriceSingle, 0),
			atLeast(colPriceTen, 0),
		},
	},
	{
		Name: TableGachaItems,
		Columns: []Column{
			{Name: ColGachaID, Parse: parseBigint},
			{Name: ColItemID, Parse: parseBigint},
			{Name: ColProbability, Parse: parseInt},
		},
		Key:    []string{ColGachaID, ColItemID},
		checks: []check{between(ColProbability, 0, ProbabilityTotal)},
		References: []Reference{
			{Column: ColGachaID, Target: TableGachas},
			{Column: ColItemID, Target: TableItems},
		},
	},
	{
		Name: TableLoginBonusRewards,
		Columns: []Column{
			{Name: ColDay, Parse: parseInt},
			{Name: ColRewardType, Parse: parseText},
			// NULL は、報酬がアイテムではないことを表す
			{Name: ColItemID, Parse: parseBigint, Nullable: true},
			{Name: ColQuantity, Parse: parseInt},
		},
		Key: []string{ColDay},
		checks: []check{
			between(ColDay, LoginBonusFirstDay, LoginBonusLastDay),
			oneOf(ColRewardType, RewardItem, RewardFreeGems, RewardCoins),
			valueOnlyWhen(ColItemID, ColRewardType, RewardItem),
			atLeast(ColQuantity, 1),
		},
		References: []Reference{{Column: ColItemID, Target: TableItems}},
	},
	{
		Name: TableProducts,
		Columns: []Column{
			{Name: ColID, Parse: parseText},
			{Name: ColPaidGems, Parse: parseBigint},
		},
		Key: []string{ColID},
		checks: []check{
			without(ColID, ":"),
			atLeast(ColPaidGems, 1),
		},
	},
	{
		Name: TableLimitedItems,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: ColItemID, Parse: parseBigint},
			{Name: colPricePaidGems, Parse: parseBigint},
			{Name: colStockTotal, Parse: parseInt},
			{Name: ColSaleStartsAt, Parse: parseTimestamp},
			{Name: ColSaleEndsAt, Parse: parseTimestamp},
		},
		Key: []string{ColID},
		checks: []check{
			atLeast(colPricePaidGems, 0),
			atLeast(colStockTotal, 0),
			after(ColSaleEndsAt, ColSaleStartsAt),
		},
		References: []Reference{{Column: ColItemID, Target: TableItems}},
	},
	{
		Name: tableNotices,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: colTitle, Parse: parseText},
			{Name: colBody, Parse: parseText},
			{Name: colPublishedAt, Parse: parseTimestamp},
		},
		Key: []string{ColID},
	},
	{
		Name: TableEvents,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: ColName, Parse: parseText},
			{Name: ColType, Parse: parseText},
			{Name: ColStartsAt, Parse: parseTimestamp},
			{Name: ColEndsAt, Parse: parseTimestamp},
		},
		Key: []string{ColID},
		checks: []check{
			oneOf(ColType, EventRanking, eventRaid, eventLimitedSale),
			after(ColEndsAt, ColStartsAt),
		},
	},
}
