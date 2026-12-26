package user

import (
	"cmp"
	"slices"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	// 1 人に決めるフレンドの人数の上限 (0 からこの値まで)。
	// サーバーの上限 (kFriendLimit の 50) に届かないようにして、
	// 申請を受け取れる余地を残す
	maxFriendCount = 20

	// フレンドが、ちょうど上限の数いる人。人数は kFriendLimit (50) と同じ
	fullFriendUserID = 1
	fullFriendCount  = 50
)

type friendship struct {
	userID       int64
	friendUserID int64
}

func friendshipsTable() userTable {
	return userTable{
		table: schema.Table{
			Name:    schema.TableFriendships,
			Columns: schema.ColumnsOf(schema.ColUserID, schema.ColFriendUserID),
			Key:     []string{schema.ColUserID, schema.ColFriendUserID},
		},
		rows: func(yield func(schema.Row) bool) {
			for _, f := range generateFriendships() {
				if !yield(schema.Row{Values: map[string]any{schema.ColUserID: f.userID, schema.ColFriendUserID: f.friendUserID}}) {
					return
				}
			}
		},
	}
}

// generateFriendships は、フレンドの関係を、両方向そろえて、主キーの順に返す。
//
// 1 人ずつ人数を決める。
// フレンドの数を決めた人の相手を先に選ぶ。
// 残りの人数を組にする。
func generateFriendships() []friendship {
	remaining := randomFriendCounts()
	friendships := fullUserFriendships(remaining)
	friendships = append(friendships, pairedFriendships(remaining)...)

	slices.SortFunc(friendships, func(a, b friendship) int {
		return cmp.Or(cmp.Compare(a.userID, b.userID), cmp.Compare(a.friendUserID, b.friendUserID))
	})
	return slices.Compact(friendships)
}

// randomFriendCounts は、1 人ずつのフレンドの人数を、番号で引けるように返す。
// 0 番は使わない。
func randomFriendCounts() []int64 {
	counts := random.New(streamFriendCount)
	remaining := make([]int64, userCount+1)
	for id := int64(1); id <= userCount; id++ {
		remaining[id] = random.Between(counts, 0, maxFriendCount)
	}
	return remaining
}

// bothDirections は、a と b の関係を、両方向の 2 行にする。
func bothDirections(a, b int64) []friendship {
	return []friendship{{a, b}, {b, a}}
}

// fullUserFriendships は、フレンドが上限の数いる人の関係を返す。
// 使った分を remaining から引く。
func fullUserFriendships(remaining []int64) []friendship {
	// 相手の札を 1 枚ずつ先に使う。
	// 相手をテストに使う人から選ぶと、
	// その人からの申請が「すでにフレンド」になる
	remaining[fullFriendUserID] = 0
	var friendships []friendship
	friendCount := 0
	for _, id := range random.Sample(random.New(streamFriendFixed), lastReservedUserID+1, userCount, userCount-lastReservedUserID) {
		if friendCount == fullFriendCount {
			break
		}
		if remaining[id] == 0 {
			continue
		}
		remaining[id]--
		friendCount++
		friendships = append(friendships, bothDirections(fullFriendUserID, id)...)
	}
	return friendships
}

// pairedFriendships は、残りの人数の分の札を配り、混ぜた札を 2 枚ずつ組にする。
// 自分どうしの組は捨てる。
// 同じ相手との 2 組目は呼び出し側で消す。
// そのため、人数は決めた数より少なくなることがあるが、多くはならない。
func pairedFriendships(remaining []int64) []friendship {
	var cards []int64
	for id, count := range remaining {
		cards = append(cards, slices.Repeat([]int64{int64(id)}, int(count))...)
	}
	var friendships []friendship
	last := int64(len(cards)) - 1
	for pair := range slices.Chunk(random.Sample(random.New(streamFriendPair), 0, last, last+1), 2) {
		if len(pair) < 2 {
			break
		}
		a, b := cards[pair[0]], cards[pair[1]]
		// テストに使う人どうしも、同じ理由でフレンドにしない
		if a == b || (a <= lastReservedUserID && b <= lastReservedUserID) {
			continue
		}
		friendships = append(friendships, bothDirections(a, b)...)
	}
	return friendships
}
