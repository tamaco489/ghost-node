package user

import (
	"iter"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

// userTable は、CSV を読まずに生成する表。
// table の列の順番は db/schema/users.sql と同じにする。
type userTable struct {
	table    schema.Table
	identity string // 番号を自動で振る列。なければ空にする
	// 主キーの順に、1 行ずつ作って返す。行が多いので、全部をメモリに載せない
	rows iter.Seq[schema.Row]
}

// userTables は、ユーザーのすべての表を、出力の順に返す。
// friend_requests は、初めは 1 行もないので入れない。
func userTables(c catalog) []userTable {
	return []userTable{
		usersTable(),
		walletsTable(),
		staminasTable(),
		loginBonusesTable(),
		inventoriesTable(c),
		presentsTable(c),
		questProgressTable(c),
		historiesTable(c),
		friendshipsTable(),
		rankingInitialScoresTable(),
	}
}
