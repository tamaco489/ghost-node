package schema

import (
	"fmt"
	"regexp"
	"strconv"
	"time"
)

// Parser は、CSV の空欄でない値を、int64、string、time.Time のどれかに直す。
type Parser func(string) (any, error)

var (
	parseSmallint = integerParser("smallint", 16)
	parseInt      = integerParser("int", 32)
	parseBigint   = integerParser("bigint", 64)
)

func integerParser(typeName string, bits int) Parser {
	return func(s string) (any, error) {
		n, err := strconv.ParseInt(s, 10, bits)
		if err != nil {
			return nil, fmt.Errorf("%s の整数ではない: %w", typeName, err)
		}
		return n, nil
	}
}

func parseText(s string) (any, error) {
	return s, nil
}

// timestampPattern は、時差付きの RFC 3339 の形。
// time.Parse は、RFC 3339 にない書き方も通すため、先に確かめる。
// timestamptz はマイクロ秒までで、細かい値は投入のときに黙って丸められる。
// そのため、小数は 6 桁までにする。
var timestampPattern = regexp.MustCompile(`^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d{1,6})?(Z|[+-]([01]\d|2[0-3]):[0-5]\d)$`)

func parseTimestamp(s string) (any, error) {
	if !timestampPattern.MatchString(s) {
		return nil, fmt.Errorf("時差付きの RFC 3339 の日時 (小数は 6 桁まで) ではない: %q", s)
	}
	t, err := time.Parse(time.RFC3339, s)
	if err != nil {
		return nil, fmt.Errorf("日時として正しくない: %w", err)
	}
	t = t.UTC()
	// PostgreSQL は 0 年を受け付けず、5 桁の年は RFC 3339 で書けない
	if t.Year() < 1 || t.Year() > 9999 {
		return nil, fmt.Errorf("日時 %q が、UTC で 1〜9999 年に入らない", s)
	}
	return t, nil
}
