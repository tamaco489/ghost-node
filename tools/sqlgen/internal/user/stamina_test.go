package user

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

func TestStaminas(t *testing.T) {
	full := 0
	over := map[int64]int{}
	for r := range staminasTable().rows {
		current := r.Integer(schema.ColCurrent)
		if current == 100 {
			full++
		}
		if current != 100 {
			over[band(current, 101, 200)]++
		}
	}
	if full != 45000 {
		t.Errorf("スタミナが 100 の人が 45000 人ではない: %d", full)
	}
	assertUniform(t, over, 0, 9)
	assertPastTimes(t, staminasTable(), schema.ColUpdatedAt)
}
