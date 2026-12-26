package user

import (
	"slices"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func TestNewCatalogは期間の外のものを選ばない(t *testing.T) {
	c := testCatalog(t)
	if want := []int64{1}; !slices.Equal(c.openGachaIDs, want) {
		t.Errorf("ガチャ: got %v, want %v", c.openGachaIDs, want)
	}
	if want := []int64{1}; !slices.Equal(c.openLimitedItemIDs, want) {
		t.Errorf("限定アイテム: got %v, want %v", c.openLimitedItemIDs, want)
	}
}

func TestNewCatalogはCSVの行の順番に左右されない(t *testing.T) {
	// testdata の items.csv は、id の順に並んでいない
	want := []catalogItem{{1, 1}, {2, 1}, {10, 200}, {11, 99}, {20, 99}}
	if got := testCatalog(t).items; !slices.Equal(got, want) {
		t.Errorf("got %v, want %v", got, want)
	}
}

func Testユーザーのデータが指す行がない(t *testing.T) {
	const period = "2026-01-01 から 2026-11-30 まで"
	testutil.RunInvalidCases(t, outputError, map[string]testutil.InvalidCase{
		"開催しているガチャがない": {
			Edits: []testutil.Edit{{File: "gachas.csv", Old: "2099-12-31T23:59:59.123456Z", New: "2026-11-30T23:59:58Z"}},
			Want:  []string{"gachas.csv: ユーザーのデータが指す行がない: " + period + "開催しているガチャ"},
		},
		"ランキングのイベントの種類が違う": {
			Edits: []testutil.Edit{{File: "events.csv", Old: "ranking", New: "raid"}},
			Want:  []string{"events.csv: ユーザーのデータが指す行がない: " + period + "開催している、id が 1 で type が ranking のイベント"},
		},
		"いくつも足りなければ、すべて返す": {
			Edits: []testutil.Edit{
				{File: "quests.csv", Old: "1,はじまりの森,1\n", New: ""},
				{File: "quest_drops.csv", Old: "1,11,0,1,1\n1,10,10000,1,3\n", New: ""},
				{File: "products.csv", Old: "gems_2,2\ngems_10,1\n", New: ""},
				{File: "limited_items.csv", Old: testutil.Start, New: "2026-01-01T00:00:01Z"},
			},
			Want: []string{
				"quests.csv: ユーザーのデータが指す行がない: クエスト",
				"products.csv: ユーザーのデータが指す行がない: 商品",
				"limited_items.csv: ユーザーのデータが指す行がない: " + period + "販売している限定アイテム",
			},
		},
	})
}
