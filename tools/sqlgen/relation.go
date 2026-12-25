package main

import "fmt"

const (
	// まとめて合成する操作を、最大の回数まで試すためのレシピ
	bulkRecipeID    = 1
	bulkRecipeCount = 20
)

// dataset は、表の名前から行を引く。ヘッダーまで読めなかった表は入れない。
// 出力の順番が変わらないように、dataset 自体は回さず、表の定義の順に引く。
type dataset map[string][]row

func (d dataset) has(tables ...string) bool {
	for _, name := range tables {
		if _, ok := d[name]; !ok {
			return false
		}
	}
	return true
}

// byID は、id が整数の表を、id から引けるようにする。
func (d dataset) byID(name string) map[int64]row {
	index := map[int64]row{}
	for _, r := range d[name] {
		if r.has(colID) {
			index[r.integer(colID)] = r
		}
	}
	return index
}

// checkRelations は、複数の表を見比べて分かる条件を確かめる。読めなかった表を使う条件は確かめない。
func checkRelations(d dataset) []error {
	var errs []error
	for _, t := range sourceTables {
		for _, ref := range t.references {
			errs = append(errs, checkReference(d, t.name, ref)...)
		}
	}
	errs = append(errs, checkHasChildren(d, tableRecipes, tableRecipeMaterials, colRecipeID, "素材")...)
	errs = append(errs, checkHasChildren(d, tableGachas, tableGachaItems, colGachaID, "中身")...)
	errs = append(errs, checkGachaProbabilities(d)...)
	errs = append(errs, checkLoginBonusDays(d)...)
	errs = append(errs, checkNotStackable(d, tableGachaItems)...)
	errs = append(errs, checkNotStackable(d, tableLimitedItems)...)
	return append(errs, checkBulkRecipeMaterials(d)...)
}

func checkReference(d dataset, name string, ref reference) []error {
	if !d.has(name, ref.target) {
		return nil
	}
	var errs []error
	targets := d.byID(ref.target)
	for _, r := range d[name] {
		if r.values[ref.column] == nil {
			continue
		}
		id := r.integer(ref.column)
		if _, ok := targets[id]; !ok {
			errs = append(errs, r.errorf(ref.column, "%s に id が %d の行がない", ref.target, id))
		}
	}
	return errs
}

// checkHasChildren は、parent のどの行にも、child の行が 1 つ以上あることを確かめる。
func checkHasChildren(d dataset, parent, child, column, label string) []error {
	if !d.has(parent, child) {
		return nil
	}
	found := map[int64]bool{}
	for _, r := range d[child] {
		if r.has(column) {
			found[r.integer(column)] = true
		}
	}
	var errs []error
	for _, r := range d[parent] {
		if r.has(colID) && !found[r.integer(colID)] {
			errs = append(errs, r.errorf(colID, "%sが %s に 1 つもない: %d", label, child, r.integer(colID)))
		}
	}
	return errs
}

func checkGachaProbabilities(d dataset) []error {
	if !d.has(tableGachas, tableGachaItems) {
		return nil
	}
	sums := map[int64]int64{}
	unreadable := map[int64]bool{}
	for _, r := range d[tableGachaItems] {
		if !r.has(colGachaID) {
			continue
		}
		id := r.integer(colGachaID)
		sums[id] += r.integer(colProbability)
		if !r.has(colProbability) {
			unreadable[id] = true
		}
	}
	var errs []error
	for _, r := range d[tableGachas] {
		id := r.integer(colID)
		sum, ok := sums[id]
		// 中身がないことは checkHasChildren が報告する
		if !r.has(colID) || !ok || unreadable[id] {
			continue
		}
		if sum != probabilityTotal {
			errs = append(errs, r.errorf(colID, "ガチャ %d の確率の合計が %d ではない: %d", id, probabilityTotal, sum))
		}
	}
	return errs
}

// checkLoginBonusDays は、ログインボーナスの報酬に、最初の日から最後の日までの行がそろっていることを確かめる。
// 欠けた日の報酬が決まらないため。day を読めない行か範囲の外の行があれば、1 つの書き誤りで誤りが 2 つ出ないよう確かめない。
func checkLoginBonusDays(d dataset) []error {
	if !d.has(tableLoginBonusRewards) {
		return nil
	}
	found := map[int64]bool{}
	for _, r := range d[tableLoginBonusRewards] {
		if !r.has(colDay) {
			return nil
		}
		day := r.integer(colDay)
		if day < loginBonusFirstDay || day > loginBonusLastDay {
			return nil
		}
		found[day] = true
	}
	var errs []error
	for day := int64(loginBonusFirstDay); day <= loginBonusLastDay; day++ {
		if !found[day] {
			errs = append(errs, fmt.Errorf("%s.csv: %s が %d の行がない", tableLoginBonusRewards, colDay, day))
		}
	}
	return errs
}

// checkNotStackable は、ジェムを払って手に入るアイテムの max_stack が 1 であることを確かめる。
// 2 以上だと、上限まで持つ人が、ジェムだけ減って何ももらえない。
func checkNotStackable(d dataset, name string) []error {
	if !d.has(name, tableItems) {
		return nil
	}
	var errs []error
	items := d.byID(tableItems)
	for _, r := range d[name] {
		item, ok := items[r.integer(colItemID)]
		if !ok || !item.has(colMaxStack) {
			continue
		}
		if stack := item.integer(colMaxStack); stack != 1 {
			errs = append(errs, r.errorf(colItemID, "アイテム %d の max_stack が 1 ではない: %d", r.integer(colItemID), stack))
		}
	}
	return errs
}

func checkBulkRecipeMaterials(d dataset) []error {
	if !d.has(tableRecipeMaterials, tableItems) {
		return nil
	}
	var errs []error
	items := d.byID(tableItems)
	for _, r := range d[tableRecipeMaterials] {
		item, ok := items[r.integer(colItemID)]
		if r.integer(colRecipeID) != bulkRecipeID || !r.has(colQuantity) || !ok || !item.has(colMaxStack) {
			continue
		}
		need := r.integer(colQuantity) * bulkRecipeCount
		if stack := item.integer(colMaxStack); stack < need {
			errs = append(errs, r.errorf(colQuantity, "アイテム %d の max_stack が、%d 回分の %d より小さい: %d", r.integer(colItemID), bulkRecipeCount, need, stack))
		}
	}
	return errs
}
