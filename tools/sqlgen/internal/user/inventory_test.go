package user

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

func TestInventoriesの枠の数(t *testing.T) {
	u := inventoriesTable(testCatalog(t))
	counts := countByUser(t, u)
	assertFixedCounts(t, counts, 41, 43, 1200)
	distribution := map[int64]int{}
	for id, n := range counts[1:] {
		if id+1 < 41 || id+1 > 43 {
			distribution[int64(n)]++
		}
	}
	assertUniform(t, distribution, 10, 100)
	assertPastTimes(t, u, schema.ColAcquiredAt)
}

func TestInventoriesはmax_stackの決まりに従う(t *testing.T) {
	maxStacks := map[int64]int64{}
	for _, r := range testData(t)[schema.TableItems] {
		maxStacks[r.Integer(schema.ColID)] = r.Integer(schema.ColMaxStack)
	}
	type slot struct{ userID, itemID int64 }
	stacked := map[slot]bool{}
	items := map[int64]bool{}
	for r := range inventoriesTable(testCatalog(t)).rows {
		itemID, quantity := r.Integer(schema.ColItemID), r.Integer(schema.ColQuantity)
		maxStack, ok := maxStacks[itemID]
		if !ok {
			t.Fatalf("アイテムがない: %v", r.Values)
		}
		if quantity < 1 || quantity > maxStack {
			t.Fatalf("数量が 1〜%d ではない: %v", maxStack, r.Values)
		}
		items[itemID] = true
		if maxStack == 1 {
			continue
		}
		key := slot{r.Integer(schema.ColUserID), itemID}
		if stacked[key] {
			t.Fatalf("重ねて持てるアイテムが 2 枠ある: %v", r.Values)
		}
		stacked[key] = true
	}
	if len(items) != len(maxStacks) {
		t.Errorf("持つ人のいないアイテムがある: %d 種類, want %d 種類", len(items), len(maxStacks))
	}
}
