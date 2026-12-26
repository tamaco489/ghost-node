package user

import (
	"fmt"
	"math/rand/v2"
	"slices"
	"time"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	lowLevelUserCount = userCount / 2
	minLevel          = 1
	maxLowLevel       = 20
	maxLevel          = 100

	// アクセストークンとリフレッシュトークンの両方が切れている人と、
	// アクセストークンだけが切れている人
	bothExpiredUserCount   = 2000
	accessExpiredUserCount = 500
)

func usersTable() userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableUsers,
			Columns: schema.ColumnsOf(schema.ColID, schema.ColName, schema.ColLevel, schema.ColCreatedAt, schema.ColAccessTokenExpiresAt, schema.ColRefreshTokenExpiresAt),
			Key:     []string{schema.ColID},
		},
		identity: schema.ColID,
		rows:     slices.Values(generateUsers()),
	}
}

// generateUsers は、ユーザーを id の順に返す。何度呼んでも同じ値になる。
func generateUsers() []schema.Row {
	lowLevel := map[int64]bool{}
	for _, id := range random.Sample(random.New(streamUserLowLevel), 1, userCount, lowLevelUserCount) {
		lowLevel[id] = true
	}
	accessExpired := map[int64]bool{}
	refreshExpired := map[int64]bool{}
	expired := random.Sample(random.New(streamUserExpired), lastReservedUserID+1, userCount, bothExpiredUserCount+accessExpiredUserCount)
	for i, id := range expired {
		accessExpired[id] = true
		refreshExpired[id] = i < bothExpiredUserCount
	}

	levels := random.New(streamUserLevel)
	createdAts := random.New(streamUserCreatedAt)
	rows := make([]schema.Row, 0, userCount)
	for id := int64(1); id <= userCount; id++ {
		rows = append(rows, schema.Row{Values: map[string]any{
			schema.ColID:                    id,
			schema.ColName:                  fmt.Sprintf("player%05d", id),
			schema.ColLevel:                 randomLevel(levels, lowLevel[id]),
			schema.ColCreatedAt:             randomPastTime(createdAts),
			schema.ColAccessTokenExpiresAt:  tokenExpiresAt(accessExpired[id]),
			schema.ColRefreshTokenExpiresAt: tokenExpiresAt(refreshExpired[id]),
		}})
	}
	return rows
}

func randomLevel(r *rand.Rand, low bool) int64 {
	if low {
		return random.Between(r, minLevel, maxLowLevel)
	}
	return random.Between(r, maxLowLevel+1, maxLevel)
}

func tokenExpiresAt(expired bool) time.Time {
	if expired {
		return expiredAt
	}
	return validAt
}
