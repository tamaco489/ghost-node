package user

import (
	"fmt"
	"math/rand/v2"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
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
		table: schema.Table{
			Name:    schema.TableHistories,
			Columns: schema.ColumnsOf(schema.ColID, schema.ColUserID, schema.ColType, schema.ColSummary, schema.ColCreatedAt),
			Key:     []string{schema.ColID},
		},
		identity: schema.ColID,
		rows: func(yield func(schema.Row) bool) {
			counts := random.New(streamHistoryCount)
			types := random.New(streamHistoryType)
			summaries := random.New(streamHistorySummary)
			createdAts := random.New(streamHistoryCreatedAt)
			historyID := int64(0)
			for id := int64(1); id <= userCount; id++ {
				count := randomCount(counts, id, 0, maxHistoryCount, fixedHistoryCounts)
				for _, createdAt := range randomPastTimes(createdAts, count) {
					historyID++
					historyType := random.Pick(types, historyTypes)
					r := schema.Row{Values: map[string]any{
						schema.ColID:        historyID,
						schema.ColUserID:    id,
						schema.ColType:      historyType,
						schema.ColSummary:   randomSummary(summaries, c, historyType),
						schema.ColCreatedAt: createdAt,
					}}
					if !yield(r) {
						return
					}
				}
			}
		},
	}
}

// randomSummary は、履歴の 1 行の文を作る。
// 文の形は、サーバーが書くものと同じにする。
func randomSummary(r *rand.Rand, c catalog, historyType string) string {
	switch historyType {
	case historyGacha:
		return fmt.Sprintf("ガチャ %d を %d 回引いた", random.Pick(r, c.openGachaIDs), random.Pick(r, []int64{1, 10}))
	case historyPaidCurrency:
		return fmt.Sprintf("商品 %s を購入した", random.Pick(r, c.productIDs))
	case historyLimitedItemPurchase:
		return fmt.Sprintf("限定アイテム %d を購入した", random.Pick(r, c.openLimitedItemIDs))
	case historySynthesis:
		return fmt.Sprintf("レシピ %d の合成に%sした", random.Pick(r, c.recipeIDs), random.Pick(r, []string{"成功", "失敗"}))
	default:
		panic("文の形がない履歴の種類: " + historyType)
	}
}
