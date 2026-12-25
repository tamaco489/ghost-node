package main

import (
	"fmt"
	"math/rand/v2"
	"slices"
	"time"
)

const (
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
	// ユーザーに関わるすべての出来事の日時は、この範囲から選ぶ
	createdFrom  = time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	createdUntil = time.Date(2026, 11, 30, 23, 59, 59, 0, time.UTC)

	// 期限切れの日時は、過去で、どの人の作成の日時よりも後にする
	expiredAt = time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	validAt   = time.Date(2099, 12, 31, 23, 59, 59, 0, time.UTC)
)

func usersTable() userTable {
	return userTable{
		table: table{
			name:    tableUsers,
			columns: columnsOf(colID, colName, colLevel, colCreatedAt, colAccessTokenExpiresAt, colRefreshTokenExpiresAt),
			key:     []string{colID},
		},
		identity: colID,
		rows:     slices.Values(generateUsers()),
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
			colCreatedAt:             randomPastTime(createdAts),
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
