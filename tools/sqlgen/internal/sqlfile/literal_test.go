package sqlfile

import (
	"strings"
	"testing"
	"time"
	"unicode/utf8"
)

func TestLiteral(t *testing.T) {
	cases := map[string]struct {
		in   any
		want string // 空なら誤りになる
	}{
		"NULL":        {nil, "NULL"},
		"負の整数":        {int64(-1), "-1"},
		"空の文字列":       {"", "''"},
		"引用符":         {"a'b''c", "'a''b''''c'"},
		"バックスラッシュ":    {`a\'b`, `'a\''b'`},
		"改行":          {"a\nb", "'a\nb'"},
		"psql の変数の形":  {":name", "':name'"},
		"日時は UTC で出す": {time.Date(2000, 1, 1, 9, 0, 0, 1000, time.FixedZone("", 9*60*60)), "'2000-01-01T00:00:00.000001Z'"},
		"NUL":         {"a\x00b", ""},
		"不正な UTF-8":   {"a\xffb", ""},
		"知らない型":       {1.5, ""},
	}
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			got, err := Literal(c.in)
			if (err != nil) != (c.want == "") {
				t.Fatalf("err = %v, want = %q", err, c.want)
			}
			if got != c.want {
				t.Errorf("got %q, want %q", got, c.want)
			}
		})
	}
}

func FuzzQuote(f *testing.F) {
	for _, s := range []string{"", "'", "''", `\'`, "a\nb", ":name", ":'name'", "日本語", "\x00", "\xff"} {
		f.Add(s)
	}
	f.Fuzz(func(t *testing.T, s string) {
		got, err := quote(s)
		if valid := utf8.ValidString(s) && !strings.Contains(s, "\x00"); valid != (err == nil) {
			t.Fatalf("quote(%q) の誤りが違う: %v", s, err)
		}
		if err != nil {
			if got != "" {
				t.Fatalf("誤りと一緒に値を返した: %q", got)
			}
			return
		}
		if restored := unquote(t, got); restored != s {
			t.Fatalf("quote(%q) = %q を戻すと %q になる", s, got, restored)
		}
	})
}

// unquote は、PostgreSQL と同じように文字列の定数を読む。
// 途中で閉じていれば失敗にする。
func unquote(t *testing.T, s string) string {
	t.Helper()
	if len(s) < 2 || s[0] != '\'' || s[len(s)-1] != '\'' {
		t.Fatalf("引用符で囲まれていない: %q", s)
	}
	var b strings.Builder
	inner := s[1 : len(s)-1]
	for i := 0; i < len(inner); i++ {
		if inner[i] == '\'' {
			i++
			if i == len(inner) || inner[i] != '\'' {
				t.Fatalf("途中で閉じている: %q", s)
			}
		}
		b.WriteByte(inner[i])
	}
	return b.String()
}
