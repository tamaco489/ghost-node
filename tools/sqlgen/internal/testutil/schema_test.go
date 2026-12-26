package testutil

import (
	"strings"
	"testing"
)

func TestParseSchemaは読めない定義を誤りにする(t *testing.T) {
	const valid = `CREATE TABLE a (
  id bigint PRIMARY KEY,
  -- 説明
  n int,
  CONSTRAINT chk_a_n CHECK (
    n >= 1
  )
);
`
	if _, err := parseSchema(valid); err != nil {
		t.Fatalf("正しい定義を読めない: %v", err)
	}
	cases := map[string]struct{ old, new string }{
		"引用符の付いた列":        {"  n int,", "  \"n\" int,"},
		"4 文字下げた列":        {"  n int,", "    n int,"},
		"1 行に 2 つの列":      {"  n int,", "  n int, m int,"},
		"制約のあとの 4 文字下げた列": {"  )\n", "  ),\n    m int\n"},
		"知らない列の指定":        {"  n int,", "  n int DEFAULT 1,"},
		"閉じていない制約":        {"  )\n", ""},
		"ALTER TABLE":     {");\n", ");\nALTER TABLE a ADD COLUMN m int;\n"},
	}
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			sql := strings.Replace(valid, c.old, c.new, 1)
			if sql == valid {
				t.Fatalf("%q がない", c.old)
			}
			if tables, err := parseSchema(sql); err == nil {
				t.Errorf("誤りにならない: %v", tables)
			}
		})
	}
}
