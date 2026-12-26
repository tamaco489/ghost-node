package user

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

func TestRankingInitialScores(t *testing.T) {
	u := rankingInitialScoresTable()
	scores := map[int64]int{}
	total := 0
	for r := range u.rows {
		if r.Integer(schema.ColEventID) != 1 {
			t.Fatalf("イベントが 1 ではない: %v", r.Values)
		}
		scores[band(r.Integer(schema.ColBestScore), 0, 1000000)]++
		total++
	}
	if total != 18240 {
		t.Errorf("参加者が 18240 人ではない: %d", total)
	}
	assertUniform(t, scores, 0, 9)
	assertPastTimes(t, u, schema.ColAchievedAt)
}
