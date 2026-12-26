package user

import (
	"errors"
	"fmt"
	"slices"
	"time"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/sqlfile"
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
func newCatalog(data schema.Dataset) (catalog, error) {
	var c catalog
	for _, r := range sortedRows(data, schema.TableItems) {
		item := catalogItem{id: r.Integer(schema.ColID), maxStack: r.Integer(schema.ColMaxStack)}
		c.items = append(c.items, item)
		if item.maxStack == 1 {
			c.singleItems = append(c.singleItems, item)
		}
	}
	c.questIDs = rowIDs(sortedRows(data, schema.TableQuests))
	c.recipeIDs = rowIDs(sortedRows(data, schema.TableRecipes))
	for _, r := range sortedRows(data, schema.TableProducts) {
		c.productIDs = append(c.productIDs, r.Text(schema.ColID))
	}
	c.openGachaIDs = rowIDs(openRows(sortedRows(data, schema.TableGachas), schema.ColStartsAt, schema.ColEndsAt))
	c.openLimitedItemIDs = rowIDs(openRows(sortedRows(data, schema.TableLimitedItems), schema.ColSaleStartsAt, schema.ColSaleEndsAt))

	var errs []error
	require := func(ok bool, name, description string) {
		if !ok {
			errs = append(errs, fmt.Errorf("%s.csv: ユーザーのデータが指す行がない: %s", name, description))
		}
	}
	require(len(c.singleItems) > 0, schema.TableItems, "max_stack が 1 のアイテム")
	require(len(c.questIDs) > 0, schema.TableQuests, "クエスト")
	require(len(c.recipeIDs) > 0, schema.TableRecipes, "レシピ")
	require(len(c.productIDs) > 0, schema.TableProducts, "商品")
	period := fmt.Sprintf("%s から %s まで", createdFrom.Format(time.DateOnly), createdUntil.Format(time.DateOnly))
	require(len(c.openGachaIDs) > 0, schema.TableGachas, period+"開催しているガチャ")
	require(len(c.openLimitedItemIDs) > 0, schema.TableLimitedItems, period+"販売している限定アイテム")
	hasRankingEvent := slices.ContainsFunc(openRows(data[schema.TableEvents], schema.ColStartsAt, schema.ColEndsAt), func(r schema.Row) bool {
		return r.Integer(schema.ColID) == rankingEventID && r.Text(schema.ColType) == schema.EventRanking
	})
	require(hasRankingEvent, schema.TableEvents, fmt.Sprintf("%s開催している、id が %d で type が %s のイベント", period, rankingEventID, schema.EventRanking))
	if err := errors.Join(errs...); err != nil {
		return catalog{}, err
	}
	return c, nil
}

func sortedRows(data schema.Dataset, name string) []schema.Row {
	return sqlfile.SortedByKey(schema.Table{Key: []string{schema.ColID}}, data[name])
}

func rowIDs(rows []schema.Row) []int64 {
	var ids []int64
	for _, r := range rows {
		ids = append(ids, r.Integer(schema.ColID))
	}
	return ids
}

// openRows は、期間が createdFrom から createdUntil までのすべてを含む行を返す。
func openRows(rows []schema.Row, start, end string) []schema.Row {
	var open []schema.Row
	for _, r := range rows {
		startsAt, _ := r.Values[start].(time.Time)
		endsAt, _ := r.Values[end].(time.Time)
		if !startsAt.After(createdFrom) && !endsAt.Before(createdUntil) {
			open = append(open, r)
		}
	}
	return open
}
