package user

import (
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const questProgressUserCount = userCount / 10

func questProgressTable(c catalog) userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableQuestProgress,
			Columns: schema.ColumnsOf(schema.ColUserID, schema.ColQuestID, schema.ColStartedAt),
			Key:     []string{schema.ColUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			started := randomUserSet(streamQuestProgressUser, questProgressUserCount)
			quests := random.New(streamQuestProgressQuest)
			startedAts := random.New(streamQuestProgressStartedAt)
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
