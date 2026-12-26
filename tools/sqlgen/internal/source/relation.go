package source

import (
	"fmt"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	// まとめて合成する操作を、最大の回数まで試すためのレシピ
	bulkRecipeID    = 1
	bulkRecipeCount = 20
)

// checkRelations は、複数の表を見比べて分かる条件を確かめる。
// 読めなかった表を使う条件は確かめない。
func checkRelations(d schema.Dataset) []error {
	var errs []error
	for _, t := range schema.SourceTables {
		for _, ref := range t.References {
			errs = append(errs, checkReference(d, t.Name, ref)...)
		}
	}
	errs = append(errs, checkHasChildren(d, schema.TableRecipes, schema.TableRecipeMaterials, schema.ColRecipeID, "素材")...)
	errs = append(errs, checkHasChildren(d, schema.TableGachas, schema.TableGachaItems, schema.ColGachaID, "中身")...)
	errs = append(errs, checkGachaProbabilities(d)...)
	errs = append(errs, checkLoginBonusDays(d)...)
	errs = append(errs, checkNotStackable(d, schema.TableGachaItems)...)
	errs = append(errs, checkNotStackable(d, schema.TableLimitedItems)...)
	return append(errs, checkBulkRecipeMaterials(d)...)
}

func checkReference(d schema.Dataset, name string, ref schema.Reference) []error {
	if !hasTables(d, name, ref.Target) {
		return nil
	}
	var errs []error
	targets := byID(d, ref.Target)
	for _, r := range d[name] {
		if r.Values[ref.Column] == nil {
			continue
		}
		id := r.Integer(ref.Column)
		if _, ok := targets[id]; !ok {
			errs = append(errs, r.Errorf(ref.Column, "%s に id が %d の行がない", ref.Target, id))
		}
	}
	return errs
}

// checkHasChildren は、parent のどの行にも、
// child の行が 1 つ以上あることを確かめる。
func checkHasChildren(d schema.Dataset, parent, child, column, label string) []error {
	if !hasTables(d, parent, child) {
		return nil
	}
	found := map[int64]bool{}
	for _, r := range d[child] {
		if r.Has(column) {
			found[r.Integer(column)] = true
		}
	}
	var errs []error
	for _, r := range d[parent] {
		if r.Has(schema.ColID) && !found[r.Integer(schema.ColID)] {
			errs = append(errs, r.Errorf(schema.ColID, "%sが %s に 1 つもない: %d", label, child, r.Integer(schema.ColID)))
		}
	}
	return errs
}

func checkGachaProbabilities(d schema.Dataset) []error {
	if !hasTables(d, schema.TableGachas, schema.TableGachaItems) {
		return nil
	}
	sums := map[int64]int64{}
	unreadable := map[int64]bool{}
	for _, r := range d[schema.TableGachaItems] {
		if !r.Has(schema.ColGachaID) {
			continue
		}
		id := r.Integer(schema.ColGachaID)
		sums[id] += r.Integer(schema.ColProbability)
		if !r.Has(schema.ColProbability) {
			unreadable[id] = true
		}
	}
	var errs []error
	for _, r := range d[schema.TableGachas] {
		id := r.Integer(schema.ColID)
		sum, ok := sums[id]
		// 中身がないことは checkHasChildren が報告する
		if !r.Has(schema.ColID) || !ok || unreadable[id] {
			continue
		}
		if sum != schema.ProbabilityTotal {
			errs = append(errs, r.Errorf(schema.ColID, "ガチャ %d の確率の合計が %d ではない: %d", id, schema.ProbabilityTotal, sum))
		}
	}
	return errs
}

// checkLoginBonusDays は、ログインボーナスの報酬に、
// 最初の日から最後の日までの行がそろっていることを確かめる。
// 欠けた日の報酬が決まらないため。
// day を読めない行か範囲の外の行があれば、確かめない。
// 1 つの書き誤りで誤りが 2 つ出ないようにするため。
func checkLoginBonusDays(d schema.Dataset) []error {
	if !hasTables(d, schema.TableLoginBonusRewards) {
		return nil
	}
	found := map[int64]bool{}
	for _, r := range d[schema.TableLoginBonusRewards] {
		if !r.Has(schema.ColDay) {
			return nil
		}
		day := r.Integer(schema.ColDay)
		if day < schema.LoginBonusFirstDay || day > schema.LoginBonusLastDay {
			return nil
		}
		found[day] = true
	}
	var errs []error
	for day := int64(schema.LoginBonusFirstDay); day <= schema.LoginBonusLastDay; day++ {
		if !found[day] {
			errs = append(errs, fmt.Errorf("%s: %s が %d の行がない", schema.FileName(schema.TableLoginBonusRewards), schema.ColDay, day))
		}
	}
	return errs
}

// checkNotStackable は、max_stack が 1 であることを確かめる。
// 対象は、ジェムを払って手に入るアイテム。
// 2 以上だと、上限まで持つ人が、ジェムだけ減って何ももらえない。
func checkNotStackable(d schema.Dataset, name string) []error {
	if !hasTables(d, name, schema.TableItems) {
		return nil
	}
	var errs []error
	items := byID(d, schema.TableItems)
	for _, r := range d[name] {
		item, ok := items[r.Integer(schema.ColItemID)]
		if !ok || !item.Has(schema.ColMaxStack) {
			continue
		}
		if stack := item.Integer(schema.ColMaxStack); stack != 1 {
			errs = append(errs, r.Errorf(schema.ColItemID, "アイテム %d の max_stack が 1 ではない: %d", r.Integer(schema.ColItemID), stack))
		}
	}
	return errs
}

func checkBulkRecipeMaterials(d schema.Dataset) []error {
	if !hasTables(d, schema.TableRecipeMaterials, schema.TableItems) {
		return nil
	}
	var errs []error
	items := byID(d, schema.TableItems)
	for _, r := range d[schema.TableRecipeMaterials] {
		item, ok := items[r.Integer(schema.ColItemID)]
		if r.Integer(schema.ColRecipeID) != bulkRecipeID || !r.Has(schema.ColQuantity) || !ok || !item.Has(schema.ColMaxStack) {
			continue
		}
		need := r.Integer(schema.ColQuantity) * bulkRecipeCount
		if stack := item.Integer(schema.ColMaxStack); stack < need {
			errs = append(errs, r.Errorf(schema.ColQuantity, "アイテム %d の max_stack が、%d 回分の %d より小さい: %d", r.Integer(schema.ColItemID), bulkRecipeCount, need, stack))
		}
	}
	return errs
}

func hasTables(d schema.Dataset, tables ...string) bool {
	for _, name := range tables {
		if _, ok := d[name]; !ok {
			return false
		}
	}
	return true
}

// byID は、id が整数の表を、id から引けるようにする。
func byID(d schema.Dataset, name string) map[int64]schema.Row {
	index := map[int64]schema.Row{}
	for _, r := range d[name] {
		if r.Has(schema.ColID) {
			index[r.Integer(schema.ColID)] = r
		}
	}
	return index
}
