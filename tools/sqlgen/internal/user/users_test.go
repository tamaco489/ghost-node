package user

import (
	"fmt"
	"slices"
	"strings"
	"testing"
	"time"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

// 全員分は大きいので、500 人おきと、期限切れの範囲の境目の前後と、期限切れの一部だけを比べる。
// 項目ごとに 1 つの乱数の列を順に使うので、途中の値が変われば、あとの人の値も変わる。
func TestWriteUsers(t *testing.T) {
	var rows []schema.Row
	for _, r := range generateUsers() {
		id := r.Integer(schema.ColID)
		expired := r.Values[schema.ColAccessTokenExpiresAt] == expiredAt
		if id <= 3 || id == lastReservedUserID+1 || id%500 == 0 || (expired && id%50 == 0) {
			rows = append(rows, r)
		}
	}
	users := usersTable()
	users.rows = slices.Values(rows)
	var b strings.Builder
	if err := writeUserTables(&b, []userTable{users}); err != nil {
		t.Fatal(err)
	}
	testutil.AssertGolden(t, "testdata/users.golden.sql", b.String())
}

func TestGenerateUsersの番号と名前(t *testing.T) {
	rows := generateUsers()
	if len(rows) != 50000 {
		t.Fatalf("50000 人ではない: %d", len(rows))
	}
	for i, r := range rows {
		id := int64(i + 1)
		if name := fmt.Sprintf("player%05d", id); r.Integer(schema.ColID) != id || r.Text(schema.ColName) != name {
			t.Fatalf("%d 行目が %s ではない: %v", id, name, r.Values)
		}
	}
}

func TestGenerateUsersのレベル(t *testing.T) {
	counts := map[int64]int{}
	for _, r := range generateUsers() {
		counts[r.Integer(schema.ColLevel)]++
	}
	cases := map[string]struct {
		low, high int64
		total     int
	}{
		"低い半分": {1, 20, 25000},
		"高い半分": {21, 100, 25000},
	}
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			total := 0
			mean := c.total / int(c.high-c.low+1)
			for level := c.low; level <= c.high; level++ {
				total += counts[level]
				if counts[level] < mean*3/4 || counts[level] > mean*5/4 {
					t.Errorf("レベル %d が一様ではない: %d 人 (平均 %d 人)", level, counts[level], mean)
				}
			}
			if total != c.total {
				t.Errorf("got %d 人, want %d 人", total, c.total)
			}
		})
	}
}

func TestGenerateUsersの作成の日時(t *testing.T) {
	days := map[string]int{}
	for _, r := range generateUsers() {
		createdAt, _ := r.Values[schema.ColCreatedAt].(time.Time)
		days[createdAt.UTC().Format(time.DateOnly)]++
	}
	n := 0
	for day := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC); day.Before(time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)); day = day.AddDate(0, 0, 1) {
		n++
		// 平均は約 150
		if count := days[day.Format(time.DateOnly)]; count < 90 || count > 210 {
			t.Errorf("%s が偏っている: %d 人", day.Format(time.DateOnly), count)
		}
	}
	if len(days) != n {
		t.Errorf("範囲の外の日がある: %d 日, want %d 日", len(days), n)
	}
}

func TestGenerateUsersのトークンの期限(t *testing.T) {
	past := time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	type expiry struct{ access, refresh bool }
	counts := map[expiry]int{}
	bands := map[int64]int{} // 5000 人ごとの、期限切れの人数
	for _, r := range generateUsers() {
		id := r.Integer(schema.ColID)
		access, _ := r.Values[schema.ColAccessTokenExpiresAt].(time.Time)
		refresh, _ := r.Values[schema.ColRefreshTokenExpiresAt].(time.Time)
		for _, at := range []time.Time{access, refresh} {
			if !at.Equal(past) && at.Year() != 2099 {
				t.Fatalf("ユーザー %d の期限が、過去でも 2099 年でもない: %v", id, at)
			}
		}
		e := expiry{access: access.Equal(past), refresh: refresh.Equal(past)}
		counts[e]++
		if !e.access && !e.refresh {
			continue
		}
		if id <= 1000 {
			t.Errorf("テストに使うユーザー %d の期限が切れている", id)
		}
		bands[(id-1)/5000]++
	}
	want := map[expiry]int{
		{access: true, refresh: true}: 2000,
		{access: true}:                500,
		{}:                            47500,
	}
	for e, n := range want {
		if counts[e] != n {
			t.Errorf("%+v: got %d 人, want %d 人", e, counts[e], n)
		}
	}
	for band := range int64(10) {
		// 平均は約 255。1 つ目だけは、1〜1000 を除くので約 204
		if bands[band] < 150 || bands[band] > 320 {
			t.Errorf("%d 番からの 5000 人に偏っている: %d 人", band*5000+1, bands[band])
		}
	}
}
