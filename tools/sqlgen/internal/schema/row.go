package schema

import (
	"fmt"
	"time"
)

// Row は、表の 1 行。
// 型に直せなかった列は Values に入れない。
// NULL は nil で入れる。
// CSV から作らない行は、File と Lines が空になる。
type Row struct {
	File   string         // 読んだ CSV のファイル名
	Values map[string]any // 列の名前から値を引く
	Lines  map[string]int // 列の名前から、CSV の行番号を引く
}

// Has は、columns のすべてに値 (NULL を含む) があるかを返す。
func (r Row) Has(columns ...string) bool {
	for _, c := range columns {
		if _, ok := r.Values[c]; !ok {
			return false
		}
	}
	return true
}

// Integer は、column の整数を返す。整数でなければ 0 を返す。
func (r Row) Integer(column string) int64 {
	n, _ := r.Values[column].(int64)
	return n
}

// Text は、column の文字列を返す。文字列でなければ空を返す。
func (r Row) Text(column string) string {
	s, _ := r.Values[column].(string)
	return s
}

// Time は、column の日時を返す。日時でなければゼロ値を返す。
func (r Row) Time(column string) time.Time {
	at, _ := r.Values[column].(time.Time)
	return at
}

// Errorf は、この行の column の「ファイル:行:列名」を付けた誤りを返す。
func (r Row) Errorf(column, format string, args ...any) error {
	return fmt.Errorf("%s:%d:%s: %w", r.File, r.Lines[column], column, fmt.Errorf(format, args...))
}

// Dataset は、表の名前から行を引く。ヘッダーまで読めなかった表は入れない。
// 出力の順番が変わらないように、Dataset 自体は回さず、表の定義の順に引く。
type Dataset map[string][]Row
