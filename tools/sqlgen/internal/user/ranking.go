package user

import (
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	rankingUserCount = 18240
	maxInitialScore  = 1000000
)

func rankingInitialScoresTable() userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableRankingInitialScores,
			Columns: schema.ColumnsOf(schema.ColEventID, schema.ColUserID, schema.ColBestScore, schema.ColAchievedAt),
			Key:     []string{schema.ColEventID, schema.ColUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			participants := randomUserSet(streamRankingUser, rankingUserCount)
			scores := random.New(streamRankingScore)
			achievedAts := random.New(streamRankingAchievedAt)
			for id := int64(1); id <= userCount; id++ {
				if !participants[id] {
					continue
				}
				r := schema.Row{Values: map[string]any{
					schema.ColEventID:    int64(rankingEventID),
					schema.ColUserID:     id,
					schema.ColBestScore:  random.Between(scores, 0, maxInitialScore),
					schema.ColAchievedAt: randomPastTime(achievedAts),
				}}
				if !yield(r) {
					return
				}
			}
		},
	}
}
