package user

import (
	"regexp"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

func TestHistoriesの件数(t *testing.T) {
	u := historiesTable(testCatalog(t))
	counts := countByUser(t, u)
	assertFixedCounts(t, counts, 21, 23, 2000)
	distribution := map[int64]int{}
	for id, n := range counts[1:] {
		if id+1 < 21 || id+1 > 23 {
			distribution[int64(n)]++
		}
	}
	assertUniform(t, distribution, 0, 50)
	assertPastTimes(t, u, schema.ColCreatedAt)
}

func TestHistoriesの種類と文(t *testing.T) {
	// 番号は、testdata にある行だけ
	patterns := map[string]*regexp.Regexp{
		"gacha":                  regexp.MustCompile(`^ガチャ 1 を (1|10) 回引いた$`),
		"paid_currency_purchase": regexp.MustCompile(`^商品 (gems_2|gems_10) を購入した$`),
		"limited_item_purchase":  regexp.MustCompile(`^限定アイテム 1 を購入した$`),
		"synthesis":              regexp.MustCompile(`^レシピ [12] の合成に(成功|失敗)した$`),
	}
	types := map[string]int{}
	total := 0
	for r := range historiesTable(testCatalog(t)).rows {
		pattern, ok := patterns[r.Text(schema.ColType)]
		if !ok || !pattern.MatchString(r.Text(schema.ColSummary)) {
			t.Fatalf("種類と文が合わない: %v", r.Values)
		}
		types[r.Text(schema.ColType)]++
		total++
	}
	for name := range patterns {
		if n := types[name]; n < total*24/100 || n > total*26/100 {
			t.Errorf("%s が偏っている: %d 件中 %d 件", name, total, n)
		}
	}
}
