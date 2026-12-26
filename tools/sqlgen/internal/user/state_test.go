package user

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

func TestWallets(t *testing.T) {
	noPaidGems := 0
	paidGems, freeGems, coins := map[int64]int{}, map[int64]int{}, map[int64]int{}
	for r := range walletsTable().rows {
		// 幅が広いので、いくつかの帯に分けて数える
		if paid := r.Integer(schema.ColPaidGems); paid == 0 {
			noPaidGems++
		} else {
			paidGems[band(paid, 3000, 30000)]++
		}
		freeGems[band(r.Integer(schema.ColFreeGems), 0, 10000)]++
		coins[band(r.Integer(schema.ColCoins), 1000, 1000000)]++
	}
	if noPaidGems != 10000 {
		t.Errorf("有償ジェムが 0 の人が 10000 人ではない: %d", noPaidGems)
	}
	assertUniform(t, paidGems, 0, 9)
	assertUniform(t, freeGems, 0, 9)
	assertUniform(t, coins, 0, 9)
}

// band は、low 以上 high 以下を 10 個の帯に分けた、value の帯の番号を返す。範囲の外なら -1 を返す。
func band(value, low, high int64) int64 {
	if value < low || value > high {
		return -1
	}
	return (value - low) * 10 / (high - low + 1)
}

func TestStaminas(t *testing.T) {
	full := 0
	over := map[int64]int{}
	for r := range staminasTable().rows {
		if current := r.Integer(schema.ColCurrent); current == 100 {
			full++
		} else {
			over[band(current, 101, 200)]++
		}
	}
	if full != 45000 {
		t.Errorf("スタミナが 100 の人が 45000 人ではない: %d", full)
	}
	assertUniform(t, over, 0, 9)
	assertPastTimes(t, staminasTable(), schema.ColUpdatedAt)
}

func TestLoginBonusesは全員が受け取ったことがない(t *testing.T) {
	for r := range loginBonusesTable().rows {
		if r.Values[schema.ColLastDate] != nil || r.Integer(schema.ColConsecutiveDays) != 0 {
			t.Fatalf("受け取ったことがある: %v", r.Values)
		}
	}
}

func Test1人に1行の表に全員がいる(t *testing.T) {
	for _, u := range []userTable{walletsTable(), staminasTable(), loginBonusesTable()} {
		t.Run(u.table.Name, func(t *testing.T) {
			for id, n := range countByUser(t, u)[1:] {
				if n != 1 {
					t.Fatalf("ユーザー %d の行の数が 1 ではない: %d", id+1, n)
				}
			}
		})
	}
}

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
