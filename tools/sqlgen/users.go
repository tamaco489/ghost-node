package main

import (
	"fmt"
	"io"
	"math/rand/v2"
	"path/filepath"
	"time"
)

const (
	usersFileName = "users.sql"

	userCount = 50000
	// 1 からこの番号までは、テストと検証に使う。トークンの期限を切らさない
	lastReservedUserID = 1000

	lowLevelUserCount = userCount / 2
	minLevel          = 1
	maxLowLevel       = 20
	maxLevel          = 100

	// アクセストークンとリフレッシュトークンの両方が切れている人と、アクセストークンだけが切れている人
	bothExpiredUserCount   = 2000
	accessExpiredUserCount = 500
)

// 実行した日によって振る舞いが変わらないように、日時はすべて固定の値にする。
var (
	createdFrom  = time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	createdUntil = time.Date(2026, 11, 30, 23, 59, 59, 0, time.UTC)

	// 期限切れの日時は、過去で、どの人の作成の日時よりも後にする
	expiredAt = time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	validAt   = time.Date(2099, 12, 31, 23, 59, 59, 0, time.UTC)
)

// usersTable は、CSV を読まずに生成する表。列の順番は db/schema/users.sql と同じにする。
var usersTable = table{
	name: tableUsers,
	columns: []column{
		{name: colID},
		{name: colName},
		{name: colLevel},
		{name: colCreatedAt},
		{name: colAccessTokenExpiresAt},
		{name: colRefreshTokenExpiresAt},
	},
	key: []string{colID},
}

func usersOutput(outputDir string) output {
	return output{
		path:  filepath.Join(outputDir, usersFileName),
		write: func(w io.Writer) error { return writeUsers(w, generateUsers()) },
	}
}

// generateUsers は、ユーザーを id の順に返す。何度呼んでも同じ値になる。
func generateUsers() []row {
	lowLevel := map[int64]bool{}
	for _, id := range randomSample(newRandom(streamUserLowLevel), 1, userCount, lowLevelUserCount) {
		lowLevel[id] = true
	}
	accessExpired := map[int64]bool{}
	refreshExpired := map[int64]bool{}
	expired := randomSample(newRandom(streamUserExpired), lastReservedUserID+1, userCount, bothExpiredUserCount+accessExpiredUserCount)
	for i, id := range expired {
		accessExpired[id] = true
		refreshExpired[id] = i < bothExpiredUserCount
	}

	levels := newRandom(streamUserLevel)
	createdAts := newRandom(streamUserCreatedAt)
	rows := make([]row, 0, userCount)
	for id := int64(1); id <= userCount; id++ {
		rows = append(rows, row{values: map[string]any{
			colID:                    id,
			colName:                  fmt.Sprintf("player%05d", id),
			colLevel:                 randomLevel(levels, lowLevel[id]),
			colCreatedAt:             time.Unix(randomBetween(createdAts, createdFrom.Unix(), createdUntil.Unix()), 0),
			colAccessTokenExpiresAt:  tokenExpiresAt(accessExpired[id]),
			colRefreshTokenExpiresAt: tokenExpiresAt(refreshExpired[id]),
		}})
	}
	return rows
}

func randomLevel(r *rand.Rand, low bool) int64 {
	if low {
		return randomBetween(r, minLevel, maxLowLevel)
	}
	return randomBetween(r, maxLowLevel+1, maxLevel)
}

func tokenExpiresAt(expired bool) time.Time {
	if expired {
		return expiredAt
	}
	return validAt
}

func writeUsers(w io.Writer, rows []row) error {
	if _, err := io.WriteString(w, "-- tools/sqlgen が生成したファイル。直接編集しない。\n"); err != nil {
		return err
	}
	if err := writeInserts(w, usersTable, rows); err != nil {
		return err
	}
	// 番号を指定して入れても、自動で振る番号は進まない。次に足す行が重複しないように進める
	_, err := fmt.Fprintf(w, "\nSELECT setval(pg_get_serial_sequence('%s', '%s'), %d);\n", tableUsers, colID, userCount)
	return err
}
