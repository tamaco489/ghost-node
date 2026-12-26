package user

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

func TestWallets(t *testing.T) {
	noPaidGems := 0
	paidGems, freeGems, coins := map[int64]int{}, map[int64]int{}, map[int64]int{}
	for r := range walletsTable().rows {
		// 幅が広いので、いくつかの帯に分けて数える
		paid := r.Integer(schema.ColPaidGems)
		if paid == 0 {
			noPaidGems++
		}
		if paid != 0 {
			paidGems[band(paid, 3000, 30000)]++
		}
		freeGems[band(r.Integer(schema.ColFreeGems), 0, 10000)]++
		coins[band(r.Integer(schema.ColCoins), 1000, 1000000)]++
	}
	if noPaidGems != 10000 {
		t.Errorf("有償ジェムが 0 の人が 10000 人ではない: %d", noPaidGems)
	}
	assertUniform(t, paidGems, 0, 9)
	assertUniform(t, freeGems, 0, 9)
	assertUniform(t, coins, 0, 9)
}
