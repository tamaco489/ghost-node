package user

import (
	"crypto/sha256"
	"fmt"
	"iter"
	"strings"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

// 出力の形を読めるように、2 人分だけを比べる。
// 全員分の値は、TestWriteUserTablesの全員分のハッシュ が比べる。
func TestWriteUserTables(t *testing.T) {
	var tables []userTable
	for _, u := range userTables(testCatalog(t))[1:] {
		u.rows = onlyUsers(u.rows, 2, 50000)
		tables = append(tables, u)
	}
	var b strings.Builder
	if err := writeUserTables(&b, tables); err != nil {
		t.Fatal(err)
	}
	testutil.AssertGolden(t, "testdata/user_tables.golden.sql", b.String())
}

// 2 人分の比較では、2 人が当たらない項目の変化に気づけない。
// 当たらない項目は、進行中のクエストなど。
// そのため、全員分を表ごとのハッシュで比べる。
func TestWriteUserTablesの全員分のハッシュ(t *testing.T) {
	c := testCatalog(t)
	// testdata のクエストは 1 件で、どの乱数でも同じ番号になるので増やす
	c.questIDs = []int64{1, 2, 3}
	var b strings.Builder
	for _, u := range userTables(c) {
		hash := sha256.New()
		if err := writeUserTables(hash, []userTable{u}); err != nil {
			t.Fatal(err)
		}
		fmt.Fprintf(&b, "%x  %s\n", hash.Sum(nil), u.table.Name)
	}
	testutil.AssertGolden(t, "testdata/user_tables.golden.sha256", b.String())
}

func Test1人に1行の表に全員がいる(t *testing.T) {
	for _, u := range []userTable{walletsTable(), staminasTable(), loginBonusesTable()} {
		t.Run(u.table.Name, func(t *testing.T) {
			for id, n := range countByUser(t, u)[1:] {
				if n != 1 {
					t.Fatalf("ユーザー %d の行の数が 1 ではない: %d", id+1, n)
				}
			}
		})
	}
}

func onlyUsers(rows iter.Seq[schema.Row], first, second int64) iter.Seq[schema.Row] {
	return func(yield func(schema.Row) bool) {
		for r := range rows {
			if id := r.Integer(schema.ColUserID); id != first && id != second {
				continue
			}
			if !yield(r) {
				return
			}
		}
	}
}

func Testユーザーの表の列が表の定義と同じ(t *testing.T) {
	defs := testutil.ReadSchema(t, "users.sql")
	// friend_requests は、行を作らない
	delete(defs, "friend_requests")
	tables := userTables(testCatalog(t))
	if len(tables) != len(defs) {
		t.Errorf("定義の表の数が %d ではない: %d", len(tables), len(defs))
	}
	for _, u := range tables {
		t.Run(u.table.Name, func(t *testing.T) {
			s := defs[u.table.Name]
			if u.identity != s.Identity {
				t.Errorf("番号を自動で振る列が違う: got %q, want %q", u.identity, s.Identity)
			}
			testutil.AssertMatchesSchema(t, s, u.table, u.rows)
		})
	}
}
