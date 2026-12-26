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

	// 時間で回復する上限。これより少ない値は、投入してからの時間で変わるので作らない
	fullStamina          = 100
	overStaminaUserCount = userCount / 10
	maxOverStamina       = 200

	questProgressUserCount = userCount / 10
)

func walletsTable() userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableWallets,
			Columns: schema.ColumnsOf(schema.ColUserID, schema.ColPaidGems, schema.ColFreeGems, schema.ColCoins),
			Key:     []string{schema.ColUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			noPaidGems := randomUserSet(random.StreamWalletNoPaidGems, noPaidGemsUserCount)
			paidGems := random.New(random.StreamWalletPaidGems)
			freeGems := random.New(random.StreamWalletFreeGems)
			coins := random.New(random.StreamWalletCoins)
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

func staminasTable() userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableStaminas,
			Columns: schema.ColumnsOf(schema.ColUserID, schema.ColCurrent, schema.ColUpdatedAt),
			Key:     []string{schema.ColUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			over := randomUserSet(random.StreamStaminaOver, overStaminaUserCount)
			currents := random.New(random.StreamStaminaCurrent)
			updatedAts := random.New(random.StreamStaminaUpdatedAt)
			for id := int64(1); id <= userCount; id++ {
				current := random.Between(currents, fullStamina+1, maxOverStamina)
				if !over[id] {
					current = fullStamina
				}
				r := schema.Row{Values: map[string]any{
					schema.ColUserID:    id,
					schema.ColCurrent:   current,
					schema.ColUpdatedAt: randomPastTime(updatedAts),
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
		table: schema.Table{
			Name:    schema.TableLoginBonuses,
			Columns: schema.ColumnsOf(schema.ColUserID, schema.ColLastDate, schema.ColConsecutiveDays),
			Key:     []string{schema.ColUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			for id := int64(1); id <= userCount; id++ {
				r := schema.Row{Values: map[string]any{
					schema.ColUserID:          id,
					schema.ColLastDate:        nil,
					schema.ColConsecutiveDays: int64(0),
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
		table: schema.Table{
			Name:    schema.TableQuestProgress,
			Columns: schema.ColumnsOf(schema.ColUserID, schema.ColQuestID, schema.ColStartedAt),
			Key:     []string{schema.ColUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			started := randomUserSet(random.StreamQuestProgressUser, questProgressUserCount)
			quests := random.New(random.StreamQuestProgressQuest)
			startedAts := random.New(random.StreamQuestProgressStartedAt)
			for id := int64(1); id <= userCount; id++ {
				if !started[id] {
					continue
				}
				r := schema.Row{Values: map[string]any{
					schema.ColUserID:    id,
					schema.ColQuestID:   random.Pick(quests, c.questIDs),
					schema.ColStartedAt: randomPastTime(startedAts),
				}}
				if !yield(r) {
					return
				}
			}
		},
	}
}
