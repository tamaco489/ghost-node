package sqlfile

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
	"time"
	"unicode/utf8"
)

// Literal は、値を SQL の定数にする。
// SQL に値を書くときは、必ずこの関数を通す。
func Literal(value any) (string, error) {
	switch v := value.(type) {
	case nil:
		return "NULL", nil
	case int64:
		return strconv.FormatInt(v, 10), nil
	case string:
		return quote(v)
	case time.Time:
		return quote(v.UTC().Format(time.RFC3339Nano))
	default:
		return "", fmt.Errorf("SQL にできない型: %T", value)
	}
}

// quote は、文字列を SQL の文字列の定数にする。
// standard_conforming_strings が on (既定) なら、\ は普通の文字になる。
// そのため、' だけを重ねる。
// psql は、' で囲んだ中の :name を変数として扱わない。
//
// DOC: https://www.postgresql.org/docs/18/sql-syntax-lexical.html#SQL-SYNTAX-STRINGS
// DOC: https://www.postgresql.org/docs/18/app-psql.html#APP-PSQL-INTERPOLATION
func quote(s string) (string, error) {
	if strings.ContainsRune(s, 0) {
		return "", errors.New("文字列に NUL がある")
	}
	if !utf8.ValidString(s) {
		return "", errors.New("文字列が UTF-8 として正しくない")
	}
	return "'" + strings.ReplaceAll(s, "'", "''") + "'", nil
}
