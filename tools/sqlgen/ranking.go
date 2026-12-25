package main

const (
	rankingUserCount = 18240
	maxInitialScore  = 1000000
)

func rankingInitialScoresTable() userTable {
	return userTable{
		table: table{
			name:    tableRankingInitialScores,
			columns: columnsOf(colEventID, colUserID, colBestScore, colAchievedAt),
			key:     []string{colEventID, colUserID},
		},
		rows: func(yield func(row) bool) {
			participants := randomUserSet(streamRankingUser, rankingUserCount)
			scores := newRandom(streamRankingScore)
			achievedAts := newRandom(streamRankingAchievedAt)
			for id := int64(1); id <= userCount; id++ {
				if !participants[id] {
					continue
				}
				r := row{values: map[string]any{
					colEventID:    int64(rankingEventID),
					colUserID:     id,
					colBestScore:  randomBetween(scores, 0, maxInitialScore),
					colAchievedAt: randomPastTime(achievedAts),
				}}
				if !yield(r) {
					return
				}
			}
		},
	}
}
