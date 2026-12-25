package main

import (
	"math/rand/v2"
)

const (
	maxPresentCount       = 20
	expiredPresentPercent = 5
	maxPresentItems       = 10
)

// 一括受け取りの上限の 100 件を試すための人と、その件数。期限切れを除いても 100 件を超えるようにする。
var fixedPresentCounts = map[int64]int64{61: 150, 62: 150, 63: 150}

var (
	presentRewards  = []string{rewardItem, rewardFreeGems, rewardCoins}
	presentMessages = []string{"運営からのプレゼント", "メンテナンスのお詫び", "イベントの参加の報酬"}
)

// presentsTable は、まだ受け取っていないプレゼントだけを作る。
func presentsTable(c catalog) userTable {
	return userTable{
		table: table{
			name: tablePresents,
			columns: columnsOf(
				colID, colUserID, colRewardType, colItemID, colQuantity, colMessage, colCreatedAt, colExpiresAt, colReceivedAt,
			),
			key: []string{colID},
		},
		identity: colID,
		rows: func(yield func(row) bool) {
			counts := newRandom(streamPresentCount)
			rewards := newRandom(streamPresentReward)
			items := newRandom(streamPresentItem)
			quantities := newRandom(streamPresentQuantity)
			messages := newRandom(streamPresentMessage)
			createdAts := newRandom(streamPresentCreatedAt)
			expiresAts := newRandom(streamPresentExpiresAt)
			presentID := int64(0)
			for id := int64(1); id <= userCount; id++ {
				count := randomCount(counts, id, 0, maxPresentCount, fixedPresentCounts)
				for _, createdAt := range randomPastTimes(createdAts, count) {
					presentID++
					r := row{values: map[string]any{
						colID:         presentID,
						colUserID:     id,
						colRewardType: randomPick(rewards, presentRewards),
						colItemID:     nil,
						colMessage:    randomPick(messages, presentMessages),
						colCreatedAt:  createdAt,
						colExpiresAt:  randomPresentExpiresAt(expiresAts),
						colReceivedAt: nil,
					}}
					switch r.text(colRewardType) {
					case rewardItem:
						item := randomPick(items, c.items)
						r.values[colItemID] = item.id
						r.values[colQuantity] = randomBetween(quantities, 1, min(maxPresentItems, item.maxStack))
					case rewardFreeGems:
						r.values[colQuantity] = randomBetween(quantities, 10, 500)
					case rewardCoins:
						r.values[colQuantity] = randomBetween(quantities, 100, 10000)
					}
					if !yield(r) {
						return
					}
				}
			}
		},
	}
}

// randomPresentExpiresAt は、一部を期限切れにし、残りを、期限なしと先の期限に半分ずつ分ける。期限なしは nil で返す。
func randomPresentExpiresAt(r *rand.Rand) any {
	choices := []any{nil, validAt}
	if randomPercent(r, expiredPresentPercent) {
		choices = []any{expiredAt}
	}
	return randomPick(r, choices)
}
