package schema

import (
	"testing"
	"time"
)

func TestParser(t *testing.T) {
	cases := map[string]struct {
		parse Parser
		in    string
		want  any // nil なら誤りになる
	}{
		"smallint の上限":        {parseSmallint, "32767", int64(32767)},
		"smallint の範囲の外":      {parseSmallint, "32768", nil},
		"int の上限":             {parseInt, "2147483647", int64(2147483647)},
		"int の範囲の外":           {parseInt, "2147483648", nil},
		"bigint の上限":          {parseBigint, "9223372036854775807", int64(9223372036854775807)},
		"bigint の範囲の外":        {parseBigint, "9223372036854775808", nil},
		"小数":                  {parseInt, "1.0", nil},
		"前に空白のある整数":           {parseInt, " 1", nil},
		"数でない値":               {parseInt, "NaN", nil},
		"文字列は前後の空白を残す":        {parseText, " a ", " a "},
		"日時は UTC に直す":         {parseTimestamp, "2000-01-01T09:00:00+09:00", time.Date(2000, 1, 1, 0, 0, 0, 0, time.UTC)},
		"マイクロ秒までの日時":          {parseTimestamp, "2000-01-01T00:00:00.000001Z", time.Date(2000, 1, 1, 0, 0, 0, 1000, time.UTC)},
		"マイクロ秒より細かい日時":        {parseTimestamp, "2000-01-01T00:00:00.0000001Z", nil},
		"時差のない日時":             {parseTimestamp, "2000-01-01T00:00:00", nil},
		"日付だけ":                {parseTimestamp, "2000-01-01", nil},
		"小数点がカンマの日時":          {parseTimestamp, "2000-01-01T00:00:00,5Z", nil},
		"時が 1 桁の日時":           {parseTimestamp, "2000-01-01T0:00:00Z", nil},
		"時差が 24 時間の日時":        {parseTimestamp, "2000-01-01T00:00:00+24:00", nil},
		"ない日付":                {parseTimestamp, "2001-02-29T00:00:00Z", nil},
		"UTC に直すと 10000 年の日時": {parseTimestamp, "9999-12-31T23:59:59-01:00", nil},
		"0 年の日時":              {parseTimestamp, "0000-01-01T00:00:00Z", nil},
	}
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			got, err := c.parse(c.in)
			if (err != nil) != (c.want == nil) {
				t.Fatalf("err = %v, want = %v", err, c.want)
			}
			if got != c.want {
				t.Errorf("got %v, want %v", got, c.want)
			}
		})
	}
}
