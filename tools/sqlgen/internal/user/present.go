package user

import (
	"math/rand/v2"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	maxPresentCount       = 20
	expiredPresentPercent = 5
	maxPresentItems       = 10
	minPresentFreeGems    = 10
	maxPresentFreeGems    = 500
	minPresentCoins       = 100
	maxPresentCoins       = 10000
)

// 一括受け取りの上限の 100 件を試すための人と、その件数。
// 期限切れを除いても 100 件を超えるようにする。
var fixedPresentCounts = map[int64]int64{61: 150, 62: 150, 63: 150}

var (
	presentRewards  = []string{schema.RewardItem, schema.RewardFreeGems, schema.RewardCoins}
	presentMessages = []string{"運営からのプレゼント", "メンテナンスのお詫び", "イベントの参加の報酬"}
)

// presentsTable は、まだ受け取っていないプレゼントだけを作る。
func presentsTable(c catalog) userTable {
	return userTable{
		table: schema.Table{
			Name: schema.TablePresents,
			Columns: schema.ColumnsOf(
				schema.ColID, schema.ColUserID, schema.ColRewardType, schema.ColItemID, schema.ColQuantity, schema.ColMessage, schema.ColCreatedAt, schema.ColExpiresAt, schema.ColReceivedAt,
			),
			Key: []string{schema.ColID},
		},
		identity: schema.ColID,
		rows: func(yield func(schema.Row) bool) {
			counts := random.New(streamPresentCount)
			rewards := random.New(streamPresentReward)
			items := random.New(streamPresentItem)
			quantities := random.New(streamPresentQuantity)
			messages := random.New(streamPresentMessage)
			createdAts := random.New(streamPresentCreatedAt)
			expiresAts := random.New(streamPresentExpiresAt)
			presentID := int64(0)
			for id := int64(1); id <= userCount; id++ {
				count := randomCount(counts, id, 0, maxPresentCount, fixedPresentCounts)
				for _, createdAt := range randomPastTimes(createdAts, count) {
					presentID++
					r := schema.Row{Values: map[string]any{
						schema.ColID:         presentID,
						schema.ColUserID:     id,
						schema.ColRewardType: random.Pick(rewards, presentRewards),
						schema.ColItemID:     nil,
						schema.ColMessage:    random.Pick(messages, presentMessages),
						schema.ColCreatedAt:  createdAt,
						schema.ColExpiresAt:  randomPresentExpiresAt(expiresAts),
						schema.ColReceivedAt: nil,
					}}
					switch r.Text(schema.ColRewardType) {
					case schema.RewardItem:
						item := random.Pick(items, c.items)
						r.Values[schema.ColItemID] = item.id
						r.Values[schema.ColQuantity] = random.Between(quantities, 1, min(maxPresentItems, item.maxStack))
					case schema.RewardFreeGems:
						r.Values[schema.ColQuantity] = random.Between(quantities, minPresentFreeGems, maxPresentFreeGems)
					case schema.RewardCoins:
						r.Values[schema.ColQuantity] = random.Between(quantities, minPresentCoins, maxPresentCoins)
					}
					if !yield(r) {
						return
					}
				}
			}
		},
	}
}

// randomPresentExpiresAt は、一部を期限切れにする。
// 残りを、期限なしと先の期限に半分ずつ分ける。
// 期限なしは nil で返す。
func randomPresentExpiresAt(r *rand.Rand) any {
	choices := []any{nil, validAt}
	if random.Percent(r, expiredPresentPercent) {
		choices = []any{expiredAt}
	}
	return random.Pick(r, choices)
}
