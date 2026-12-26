package user

import (
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	// 限定アイテムを買えない人
	noPaidGemsUserCount = userCount / 5
	minPaidGems         = 3000
	maxPaidGems         = 30000
	maxFreeGems         = 10000
	minCoins            = 1000
	maxCoins            = 1000000
)

func walletsTable() userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableWallets,
			Columns: schema.ColumnsOf(schema.ColUserID, schema.ColPaidGems, schema.ColFreeGems, schema.ColCoins),
			Key:     []string{schema.ColUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			noPaidGems := randomUserSet(streamWalletNoPaidGems, noPaidGemsUserCount)
			paidGems := random.New(streamWalletPaidGems)
			freeGems := random.New(streamWalletFreeGems)
			coins := random.New(streamWalletCoins)
			for id := int64(1); id <= userCount; id++ {
				paid := random.Between(paidGems, minPaidGems, maxPaidGems)
				if noPaidGems[id] {
					paid = 0
				}
				r := schema.Row{Values: map[string]any{
					schema.ColUserID:   id,
					schema.ColPaidGems: paid,
					schema.ColFreeGems: random.Between(freeGems, 0, maxFreeGems),
					schema.ColCoins:    random.Between(coins, minCoins, maxCoins),
				}}
				if !yield(r) {
					return
				}
			}
		},
	}
}
