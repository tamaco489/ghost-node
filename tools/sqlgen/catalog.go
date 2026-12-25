package main

import (
	"errors"
	"fmt"
	"slices"
	"time"
)

// ランキングの初期のスコアを作るイベント。負荷をかけるイベントと同じにする。
const rankingEventID = 1

type catalogItem struct {
	id       int64
	maxStack int64
}

// catalog は、ユーザーのデータが指すマスターの行。どれも空ではなく、主キーの順に並ぶ。
type catalog struct {
	items       []catalogItem
	singleItems []catalogItem // items のうち、1 つずつ別の枠で持つもの
	questIDs    []int64
	recipeIDs   []int64
	productIDs  []string
	// 履歴の日時の範囲に、ずっと開催か販売をしているもの
	openGachaIDs       []int64
	openLimitedItemIDs []int64
}

// newCatalog は、検査の済んだ data から、ユーザーのデータが指す行を集める。足りないものがあれば、すべての誤りを返す。
func newCatalog(data dataset) (catalog, error) {
	var c catalog
	for _, r := range sortedRows(data, tableItems) {
		item := catalogItem{id: r.integer(colID), maxStack: r.integer(colMaxStack)}
		c.items = append(c.items, item)
		if item.maxStack == 1 {
			c.singleItems = append(c.singleItems, item)
		}
	}
	c.questIDs = rowIDs(sortedRows(data, tableQuests))
	c.recipeIDs = rowIDs(sortedRows(data, tableRecipes))
	for _, r := range sortedRows(data, tableProducts) {
		c.productIDs = append(c.productIDs, r.text(colID))
	}
	c.openGachaIDs = rowIDs(openRows(sortedRows(data, tableGachas), colStartsAt, colEndsAt))
	c.openLimitedItemIDs = rowIDs(openRows(sortedRows(data, tableLimitedItems), colSaleStartsAt, colSaleEndsAt))

	var errs []error
	require := func(ok bool, name, description string) {
		if !ok {
			errs = append(errs, fmt.Errorf("%s.csv: ユーザーのデータが指す行がない: %s", name, description))
		}
	}
	require(len(c.singleItems) > 0, tableItems, "max_stack が 1 のアイテム")
	require(len(c.questIDs) > 0, tableQuests, "クエスト")
	require(len(c.recipeIDs) > 0, tableRecipes, "レシピ")
	require(len(c.productIDs) > 0, tableProducts, "商品")
	period := fmt.Sprintf("%s から %s まで", createdFrom.Format(time.DateOnly), createdUntil.Format(time.DateOnly))
	require(len(c.openGachaIDs) > 0, tableGachas, period+"開催しているガチャ")
	require(len(c.openLimitedItemIDs) > 0, tableLimitedItems, period+"販売している限定アイテム")
	hasRankingEvent := slices.ContainsFunc(openRows(data[tableEvents], colStartsAt, colEndsAt), func(r row) bool {
		return r.integer(colID) == rankingEventID && r.text(colType) == eventRanking
	})
	require(hasRankingEvent, tableEvents, fmt.Sprintf("%s開催している、id が %d で type が %s のイベント", period, rankingEventID, eventRanking))
	if err := errors.Join(errs...); err != nil {
		return catalog{}, err
	}
	return c, nil
}

func sortedRows(data dataset, name string) []row {
	return sortedByKey(table{key: []string{colID}}, data[name])
}

func rowIDs(rows []row) []int64 {
	var ids []int64
	for _, r := range rows {
		ids = append(ids, r.integer(colID))
	}
	return ids
}

// openRows は、期間が createdFrom から createdUntil までのすべてを含む行を返す。
func openRows(rows []row, start, end string) []row {
	var open []row
	for _, r := range rows {
		startsAt, _ := r.values[start].(time.Time)
		endsAt, _ := r.values[end].(time.Time)
		if !startsAt.After(createdFrom) && !endsAt.Before(createdUntil) {
			open = append(open, r)
		}
	}
	return open
}
