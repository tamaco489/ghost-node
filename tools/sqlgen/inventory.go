package main

const (
	minInventoryCount = 10
	maxInventoryCount = 100
)

// 所持品の一覧を、多くの枠で試すための人と、その枠の数。いくつか捨てても 1,000 枠を下回らないようにする。
var fixedInventoryCounts = map[int64]int64{41: 1200, 42: 1200, 43: 1200}

func inventoriesTable(c catalog) userTable {
	return userTable{
		table: table{
			name:    tableInventories,
			columns: columnsOf(colItemUID, colUserID, colItemID, colQuantity, colAcquiredAt),
			key:     []string{colItemUID},
		},
		identity: colItemUID,
		rows: func(yield func(row) bool) {
			counts := newRandom(streamInventoryCount)
			items := newRandom(streamInventoryItem)
			quantities := newRandom(streamInventoryQuantity)
			acquiredAts := newRandom(streamInventoryAcquiredAt)
			uid := int64(0)
			for id := int64(1); id <= userCount; id++ {
				count := randomCount(counts, id, minInventoryCount, maxInventoryCount, fixedInventoryCounts)
				held := map[int64]bool{}
				for _, acquiredAt := range randomPastTimes(acquiredAts, count) {
					item := randomPick(items, c.items)
					// 重ねて持てるアイテムは 1 人 1 枠なので、2 つ目は、枠を分けて持つアイテムに替える
					if item.maxStack > 1 && held[item.id] {
						item = randomPick(items, c.singleItems)
					}
					held[item.id] = true
					uid++
					r := row{values: map[string]any{
						colItemUID:    uid,
						colUserID:     id,
						colItemID:     item.id,
						colQuantity:   randomBetween(quantities, 1, item.maxStack),
						colAcquiredAt: acquiredAt,
					}}
					if !yield(r) {
						return
					}
				}
			}
		},
	}
}
