package main

import (
	"fmt"
	"slices"
	"strings"
	"time"
)

const (
	categoryWeapon     = "weapon"
	categoryArmor      = "armor"
	categoryMaterial   = "material"
	categoryConsumable = "consumable"

	rewardItem     = "item"
	rewardFreeGems = "free_gems"
	rewardCoins    = "coins"

	eventRanking     = "ranking"
	eventRaid        = "raid"
	eventLimitedSale = "limited_sale"

	// 確率は万分率で持つ
	probabilityTotal = 10000

	// ログインボーナスは、この範囲の日で一巡する
	loginBonusFirstDay = 1
	loginBonusLastDay  = 7
)

// check は、1 行で分かる条件。型に直せなかった列か、NULL が needs にあれば確かめない。
// NULL は、DB の CHECK と同じように通す。NULL かどうかを見る条件は、nullable に書く。
type check struct {
	column   string   // 誤りの場所として報告する列
	needs    []string // 条件に使う列
	nullable bool     // true なら、NULL の行も確かめる
	ok       func(row) bool
	message  string
}

func (c check) run(r row) error {
	if !r.has(c.needs...) {
		return nil
	}
	hasNull := slices.ContainsFunc(c.needs, func(name string) bool { return r.values[name] == nil })
	if hasNull && !c.nullable {
		return nil
	}
	if c.ok(r) {
		return nil
	}
	value := r.values[c.column]
	if value == nil {
		return r.errorf(c.column, "%s: 空欄", c.message)
	}
	return r.errorf(c.column, "%s: %v", c.message, value)
}

func atLeast(column string, low int64) check {
	return check{
		column:  column,
		needs:   []string{column},
		ok:      func(r row) bool { return r.integer(column) >= low },
		message: fmt.Sprintf("%d 以上ではない", low),
	}
}

func between(column string, low, high int64) check {
	return check{
		column:  column,
		needs:   []string{column},
		ok:      func(r row) bool { return low <= r.integer(column) && r.integer(column) <= high },
		message: fmt.Sprintf("%d〜%d ではない", low, high),
	}
}

func oneOf(column string, values ...string) check {
	return check{
		column:  column,
		needs:   []string{column},
		ok:      func(r row) bool { return slices.Contains(values, r.text(column)) },
		message: strings.Join(values, "、") + " のどれでもない",
	}
}

func without(column, substring string) check {
	return check{
		column:  column,
		needs:   []string{column},
		ok:      func(r row) bool { return !strings.Contains(r.text(column), substring) },
		message: fmt.Sprintf("%q を含む", substring),
	}
}

func notLess(column, lower string) check {
	return check{
		column:  column,
		needs:   []string{column, lower},
		ok:      func(r row) bool { return r.integer(lower) <= r.integer(column) },
		message: lower + " より小さい",
	}
}

func after(column, start string) check {
	return check{
		column: column,
		needs:  []string{column, start},
		ok: func(r row) bool {
			startsAt, _ := r.values[start].(time.Time)
			endsAt, _ := r.values[column].(time.Time)
			return startsAt.Before(endsAt)
		},
		message: start + " より後ではない",
	}
}

// valueOnlyWhen は、other が want の行だけに値があり、ほかの行は NULL であることを確かめる。
func valueOnlyWhen(column, other, want string) check {
	return check{
		column:   column,
		needs:    []string{column, other},
		nullable: true,
		ok:       func(r row) bool { return (r.text(other) == want) == (r.values[column] != nil) },
		message:  fmt.Sprintf("%s が %s のときだけ値を書き、ほかは空欄にする", other, want),
	}
}

// equipmentNotStackable は、武器と防具を 1 つずつ別の枠で持たせるための条件。
var equipmentNotStackable = check{
	column: colMaxStack,
	needs:  []string{colCategory, colMaxStack},
	ok: func(r row) bool {
		equipment := []string{categoryWeapon, categoryArmor}
		return !slices.Contains(equipment, r.text(colCategory)) || r.integer(colMaxStack) == 1
	},
	message: "武器と防具では 1 にする",
}

func checkRows(t table, rows []row) []error {
	var errs []error
	for _, r := range rows {
		for _, c := range t.checks {
			if err := c.run(r); err != nil {
				errs = append(errs, err)
			}
		}
	}
	return append(errs, checkDuplicateKeys(t, rows)...)
}

func checkDuplicateKeys(t table, rows []row) []error {
	var errs []error
	firstLines := map[string]int{}
	for _, r := range rows {
		if !r.has(t.key...) {
			continue
		}
		values := make([]string, 0, len(t.key))
		for _, name := range t.key {
			values = append(values, fmt.Sprint(r.values[name]))
		}
		key := strings.Join(values, ",")
		if first, ok := firstLines[key]; ok {
			errs = append(errs, r.errorf(t.key[0], "主キー (%s) が %d 行目と重複している", key, first))
			continue
		}
		firstLines[key] = r.lines[t.key[0]]
	}
	return errs
}
