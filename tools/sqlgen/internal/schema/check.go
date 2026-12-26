package schema

import (
	"fmt"
	"slices"
	"strings"
	"time"
)

// 列に入る値の種類と、値の範囲。
const (
	categoryWeapon     = "weapon"
	categoryArmor      = "armor"
	categoryMaterial   = "material"
	categoryConsumable = "consumable"

	RewardItem     = "item"
	RewardFreeGems = "free_gems"
	RewardCoins    = "coins"

	EventRanking     = "ranking"
	eventRaid        = "raid"
	eventLimitedSale = "limited_sale"

	// 確率は万分率で持つ
	ProbabilityTotal = 10000

	// ログインボーナスは、この範囲の日で一巡する
	LoginBonusFirstDay = 1
	LoginBonusLastDay  = 7
)

// check は、1 行で分かる条件。型に直せなかった列か、NULL が needs にあれば確かめない。
// NULL は、DB の CHECK と同じように通す。NULL かどうかを見る条件は、nullable に書く。
type check struct {
	column   string   // 誤りの場所として報告する列
	needs    []string // 条件に使う列
	nullable bool     // true なら、NULL の行も確かめる
	ok       func(Row) bool
	message  string
}

func (c check) run(r Row) error {
	if !r.Has(c.needs...) {
		return nil
	}
	hasNull := slices.ContainsFunc(c.needs, func(name string) bool { return r.Values[name] == nil })
	if hasNull && !c.nullable {
		return nil
	}
	if c.ok(r) {
		return nil
	}
	value := r.Values[c.column]
	if value == nil {
		return r.Errorf(c.column, "%s: 空欄", c.message)
	}
	return r.Errorf(c.column, "%s: %v", c.message, value)
}

func atLeast(column string, low int64) check {
	return check{
		column:  column,
		needs:   []string{column},
		ok:      func(r Row) bool { return r.Integer(column) >= low },
		message: fmt.Sprintf("%d 以上ではない", low),
	}
}

func between(column string, low, high int64) check {
	return check{
		column:  column,
		needs:   []string{column},
		ok:      func(r Row) bool { return low <= r.Integer(column) && r.Integer(column) <= high },
		message: fmt.Sprintf("%d〜%d ではない", low, high),
	}
}

func oneOf(column string, values ...string) check {
	return check{
		column:  column,
		needs:   []string{column},
		ok:      func(r Row) bool { return slices.Contains(values, r.Text(column)) },
		message: strings.Join(values, "、") + " のどれでもない",
	}
}

func without(column, substring string) check {
	return check{
		column:  column,
		needs:   []string{column},
		ok:      func(r Row) bool { return !strings.Contains(r.Text(column), substring) },
		message: fmt.Sprintf("%q を含む", substring),
	}
}

func notLess(column, lower string) check {
	return check{
		column:  column,
		needs:   []string{column, lower},
		ok:      func(r Row) bool { return r.Integer(lower) <= r.Integer(column) },
		message: lower + " より小さい",
	}
}

func after(column, start string) check {
	return check{
		column: column,
		needs:  []string{column, start},
		ok: func(r Row) bool {
			startsAt, _ := r.Values[start].(time.Time)
			endsAt, _ := r.Values[column].(time.Time)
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
		ok:       func(r Row) bool { return (r.Text(other) == want) == (r.Values[column] != nil) },
		message:  fmt.Sprintf("%s が %s のときだけ値を書き、ほかは空欄にする", other, want),
	}
}

// equipmentNotStackable は、武器と防具を 1 つずつ別の枠で持たせるための条件。
var equipmentNotStackable = check{
	column: ColMaxStack,
	needs:  []string{colCategory, ColMaxStack},
	ok: func(r Row) bool {
		equipment := []string{categoryWeapon, categoryArmor}
		return !slices.Contains(equipment, r.Text(colCategory)) || r.Integer(ColMaxStack) == 1
	},
	message: "武器と防具では 1 にする",
}

// CheckRows は、1 つの表の中で分かる条件と、主キーの重複を確かめる。
func CheckRows(t Table, rows []Row) []error {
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

func checkDuplicateKeys(t Table, rows []Row) []error {
	var errs []error
	firstLines := map[string]int{}
	for _, r := range rows {
		if !r.Has(t.Key...) {
			continue
		}
		values := make([]string, 0, len(t.Key))
		for _, name := range t.Key {
			values = append(values, fmt.Sprint(r.Values[name]))
		}
		key := strings.Join(values, ",")
		if first, ok := firstLines[key]; ok {
			errs = append(errs, r.Errorf(t.Key[0], "主キー (%s) が %d 行目と重複している", key, first))
			continue
		}
		firstLines[key] = r.Lines[t.Key[0]]
	}
	return errs
}
