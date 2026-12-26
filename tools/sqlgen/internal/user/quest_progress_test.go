package user

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

func TestQuestProgress(t *testing.T) {
	c := testCatalog(t)
	c.questIDs = []int64{7, 8, 9}
	u := questProgressTable(c)
	quests := map[int64]int{}
	total := 0
	for r := range u.rows {
		quests[r.Integer(schema.ColQuestID)]++
		total++
	}
	if total != 5000 {
		t.Errorf("進行中のクエストがある人が 5000 人ではない: %d", total)
	}
	assertUniform(t, quests, 7, 9)
	assertPastTimes(t, u, schema.ColStartedAt)
}
