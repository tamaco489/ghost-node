package user

import (
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	// 時間で回復する上限。
	// これより少ない値は、投入してからの時間で変わるので作らない
	fullStamina          = 100
	overStaminaUserCount = userCount / 10
	maxOverStamina       = 200
)

func staminasTable() userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableStaminas,
			Columns: schema.ColumnsOf(schema.ColUserID, schema.ColCurrent, schema.ColUpdatedAt),
			Key:     []string{schema.ColUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			over := randomUserSet(streamStaminaOver, overStaminaUserCount)
			currents := random.New(streamStaminaCurrent)
			updatedAts := random.New(streamStaminaUpdatedAt)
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
