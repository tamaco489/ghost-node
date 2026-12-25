package main

import (
	"fmt"
	"math/rand/v2"
)

const (
	maxHistoryCount = 50

	historyGacha               = "gacha"
	historyPaidCurrency        = "paid_currency_purchase"
	historyLimitedItemPurchase = "limited_item_purchase"
	historySynthesis           = "synthesis"
)

// 20 件ずつで 100 ページ目まで読むための人と、その件数。
var fixedHistoryCounts = map[int64]int64{21: 2000, 22: 2000, 23: 2000}

var historyTypes = []string{historyGacha, historyPaidCurrency, historyLimitedItemPurchase, historySynthesis}

func historiesTable(c catalog) userTable {
	return userTable{
		table: table{
			name:    tableHistories,
			columns: columnsOf(colID, colUserID, colType, colSummary, colCreatedAt),
			key:     []string{colID},
		},
		identity: colID,
		rows: func(yield func(row) bool) {
			counts := newRandom(streamHistoryCount)
			types := newRandom(streamHistoryType)
			summaries := newRandom(streamHistorySummary)
			createdAts := newRandom(streamHistoryCreatedAt)
			historyID := int64(0)
			for id := int64(1); id <= userCount; id++ {
				count := randomCount(counts, id, 0, maxHistoryCount, fixedHistoryCounts)
				for _, createdAt := range randomPastTimes(createdAts, count) {
					historyID++
					historyType := randomPick(types, historyTypes)
					r := row{values: map[string]any{
						colID:        historyID,
						colUserID:    id,
						colType:      historyType,
						colSummary:   randomSummary(summaries, c, historyType),
						colCreatedAt: createdAt,
					}}
					if !yield(r) {
						return
					}
				}
			}
		},
	}
}

// randomSummary は、履歴の 1 行の文を作る。文の形は、サーバーが書くものと同じにする。
func randomSummary(r *rand.Rand, c catalog, historyType string) string {
	switch historyType {
	case historyGacha:
		return fmt.Sprintf("ガチャ %d を %d 回引いた", randomPick(r, c.openGachaIDs), randomPick(r, []int64{1, 10}))
	case historyPaidCurrency:
		return fmt.Sprintf("商品 %s を購入した", randomPick(r, c.productIDs))
	case historyLimitedItemPurchase:
		return fmt.Sprintf("限定アイテム %d を購入した", randomPick(r, c.openLimitedItemIDs))
	default:
		return fmt.Sprintf("レシピ %d の合成に%sした", randomPick(r, c.recipeIDs), randomPick(r, []string{"成功", "失敗"}))
	}
}
