package main

const (
	// 限定アイテムを買えない人
	noPaidGemsUserCount = userCount / 5
	minPaidGems         = 3000
	maxPaidGems         = 30000
	maxFreeGems         = 10000
	minCoins            = 1000
	maxCoins            = 1000000

	// 時間で回復する上限。これより少ない値は、投入してからの時間で変わるので作らない
	fullStamina          = 100
	overStaminaUserCount = userCount / 10
	maxOverStamina       = 200

	questProgressUserCount = userCount / 10
)

func walletsTable() userTable {
	return userTable{
		table: table{
			name:    tableWallets,
			columns: columnsOf(colUserID, colPaidGems, colFreeGems, colCoins),
			key:     []string{colUserID},
		},
		rows: func(yield func(row) bool) {
			noPaidGems := randomUserSet(streamWalletNoPaidGems, noPaidGemsUserCount)
			paidGems := newRandom(streamWalletPaidGems)
			freeGems := newRandom(streamWalletFreeGems)
			coins := newRandom(streamWalletCoins)
			for id := int64(1); id <= userCount; id++ {
				paid := randomBetween(paidGems, minPaidGems, maxPaidGems)
				if noPaidGems[id] {
					paid = 0
				}
				r := row{values: map[string]any{
					colUserID:   id,
					colPaidGems: paid,
					colFreeGems: randomBetween(freeGems, 0, maxFreeGems),
					colCoins:    randomBetween(coins, minCoins, maxCoins),
				}}
				if !yield(r) {
					return
				}
			}
		},
	}
}

func staminasTable() userTable {
	return userTable{
		table: table{
			name:    tableStaminas,
			columns: columnsOf(colUserID, colCurrent, colUpdatedAt),
			key:     []string{colUserID},
		},
		rows: func(yield func(row) bool) {
			over := randomUserSet(streamStaminaOver, overStaminaUserCount)
			currents := newRandom(streamStaminaCurrent)
			updatedAts := newRandom(streamStaminaUpdatedAt)
			for id := int64(1); id <= userCount; id++ {
				current := randomBetween(currents, fullStamina+1, maxOverStamina)
				if !over[id] {
					current = fullStamina
				}
				r := row{values: map[string]any{
					colUserID:    id,
					colCurrent:   current,
					colUpdatedAt: randomPastTime(updatedAts),
				}}
				if !yield(r) {
					return
				}
			}
		},
	}
}

// loginBonusesTable は、全員を、まだ 1 回も受け取っていない状態にする。
// 日付を入れると、投入した日によって、連続するかどうかが変わる。
func loginBonusesTable() userTable {
	return userTable{
		table: table{
			name:    tableLoginBonuses,
			columns: columnsOf(colUserID, colLastDate, colConsecutiveDays),
			key:     []string{colUserID},
		},
		rows: func(yield func(row) bool) {
			for id := int64(1); id <= userCount; id++ {
				r := row{values: map[string]any{
					colUserID:          id,
					colLastDate:        nil,
					colConsecutiveDays: int64(0),
				}}
				if !yield(r) {
					return
				}
			}
		},
	}
}

func questProgressTable(c catalog) userTable {
	return userTable{
		table: table{
			name:    tableQuestProgress,
			columns: columnsOf(colUserID, colQuestID, colStartedAt),
			key:     []string{colUserID},
		},
		rows: func(yield func(row) bool) {
			started := randomUserSet(streamQuestProgressUser, questProgressUserCount)
			quests := newRandom(streamQuestProgressQuest)
			startedAts := newRandom(streamQuestProgressStartedAt)
			for id := int64(1); id <= userCount; id++ {
				if !started[id] {
					continue
				}
				r := row{values: map[string]any{
					colUserID:    id,
					colQuestID:   randomPick(quests, c.questIDs),
					colStartedAt: randomPastTime(startedAts),
				}}
				if !yield(r) {
					return
				}
			}
		},
	}
}
