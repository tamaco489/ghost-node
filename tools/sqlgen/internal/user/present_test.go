package user

import (
	"testing"
	"time"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

func TestPresentsの件数(t *testing.T) {
	u := presentsTable(testCatalog(t))
	counts := countByUser(t, u)
	assertFixedCounts(t, counts, 61, 63, 150)
	distribution := map[int64]int{}
	for id, n := range counts[1:] {
		if id+1 < 61 || id+1 > 63 {
			distribution[int64(n)]++
		}
	}
	assertUniform(t, distribution, 0, 20)
	assertPastTimes(t, u, schema.ColCreatedAt)
}

func TestPresentsの期限(t *testing.T) {
	past := time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	total, none, expired := 0, 0, 0
	valid := map[int64]int{} // 件数の多い人の、期限切れでない件数
	for r := range presentsTable(testCatalog(t)).rows {
		total++
		at, ok := r.Values[schema.ColExpiresAt].(time.Time)
		switch {
		case !ok:
			none++
		case at.Equal(past):
			expired++
			continue
		case at.Year() != 2099:
			t.Fatalf("期限が、過去でも 2099 年でもない: %v", r.Values)
		}
		if id := r.Integer(schema.ColUserID); 61 <= id && id <= 63 {
			valid[id]++
		}
	}
	// 期限切れは 5%。残りの半分が期限なし
	if expired < total*48/1000 || expired > total*52/1000 {
		t.Errorf("期限切れが 5%% から離れている: %d 件中 %d 件", total, expired)
	}
	if none < total*46/100 || none > total*49/100 {
		t.Errorf("期限なしが 47.5%% から離れている: %d 件中 %d 件", total, none)
	}
	for id := int64(61); id <= 63; id++ {
		if valid[id] <= 100 {
			t.Errorf("ユーザー %d の期限切れでないプレゼントが 100 件を超えない: %d", id, valid[id])
		}
	}
}

func TestPresentsの報酬(t *testing.T) {
	maxStacks := map[int64]int64{}
	for _, r := range testData(t)[schema.TableItems] {
		maxStacks[r.Integer(schema.ColID)] = r.Integer(schema.ColMaxStack)
	}
	rewards := map[string]int{}
	total := 0
	for r := range presentsTable(testCatalog(t)).rows {
		reward := r.Text(schema.ColRewardType)
		rewards[reward]++
		total++
		if r.Values[schema.ColReceivedAt] != nil {
			t.Fatalf("受け取り済みになっている: %v", r.Values)
		}
		if (reward == "item") != (r.Values[schema.ColItemID] != nil) {
			t.Fatalf("報酬の種類とアイテムが合わない: %v", r.Values)
		}
		quantity := r.Integer(schema.ColQuantity)
		if quantity < 1 || (reward == "item" && quantity > maxStacks[r.Integer(schema.ColItemID)]) {
			t.Fatalf("数量が 1 より小さいか、max_stack を超える: %v", r.Values)
		}
	}
	for _, reward := range []string{"item", "free_gems", "coins"} {
		if n := rewards[reward]; n < total*32/100 || n > total*35/100 {
			t.Errorf("%s が偏っている: %d 件中 %d 件", reward, total, n)
		}
	}
}
