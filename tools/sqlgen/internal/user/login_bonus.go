package user

import "github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"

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
