package user

import (
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	minInventoryCount = 10
	maxInventoryCount = 100
)

// 所持品の一覧を、多くの枠で試すための人と、その枠の数。いくつか捨てても 1,000 枠を下回らないようにする。
var fixedInventoryCounts = map[int64]int64{41: 1200, 42: 1200, 43: 1200}

func inventoriesTable(c catalog) userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableInventories,
			Columns: schema.ColumnsOf(schema.ColItemUID, schema.ColUserID, schema.ColItemID, schema.ColQuantity, schema.ColAcquiredAt),
			Key:     []string{schema.ColItemUID},
		},
		identity: schema.ColItemUID,
		rows: func(yield func(schema.Row) bool) {
			counts := random.New(random.StreamInventoryCount)
			items := random.New(random.StreamInventoryItem)
			quantities := random.New(random.StreamInventoryQuantity)
			acquiredAts := random.New(random.StreamInventoryAcquiredAt)
			uid := int64(0)
			for id := int64(1); id <= userCount; id++ {
				count := randomCount(counts, id, minInventoryCount, maxInventoryCount, fixedInventoryCounts)
				held := map[int64]bool{}
				for _, acquiredAt := range randomPastTimes(acquiredAts, count) {
					item := random.Pick(items, c.items)
					// 重ねて持てるアイテムは 1 人 1 枠なので、2 つ目は、枠を分けて持つアイテムに替える
					if item.maxStack > 1 && held[item.id] {
						item = random.Pick(items, c.singleItems)
					}
					held[item.id] = true
					uid++
					r := schema.Row{Values: map[string]any{
						schema.ColItemUID:    uid,
						schema.ColUserID:     id,
						schema.ColItemID:     item.id,
						schema.ColQuantity:   random.Between(quantities, 1, item.maxStack),
						schema.ColAcquiredAt: acquiredAt,
					}}
					if !yield(r) {
						return
					}
				}
			}
		},
	}
}
