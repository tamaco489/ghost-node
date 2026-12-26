package user

import (
	"cmp"
	"slices"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

const (
	// 1 人に決めるフレンドの人数の上限 (0 からこの値まで)。
	// サーバーの上限 (kFriendLimit の 50) に届かないようにして、申請を受け取れる余地を残す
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
// 1 人ずつ人数を決め、その数だけ札を配って、混ぜた札を 2 枚ずつ組にする。
// 自分どうしと、同じ相手との 2 組目は捨てるので、人数は決めた数より少なくなることがあるが、多くはならない。
func generateFriendships() []friendship {
	counts := random.New(random.StreamFriendCount)
	remaining := make([]int64, userCount+1)
	for id := int64(1); id <= userCount; id++ {
		remaining[id] = random.Between(counts, 0, maxFriendCount)
	}

	var friendships []friendship
	add := func(a, b int64) {
		friendships = append(friendships, friendship{a, b}, friendship{b, a})
	}

	// 相手の札を 1 枚ずつ先に使う。相手をテストに使う人から選ぶと、その人からの申請が「すでにフレンド」になる
	remaining[fullFriendUserID] = 0
	friendCount := 0
	for _, id := range random.Sample(random.New(random.StreamFriendFixed), lastReservedUserID+1, userCount, userCount-lastReservedUserID) {
		if friendCount == fullFriendCount {
			break
		}
		if remaining[id] == 0 {
			continue
		}
		remaining[id]--
		friendCount++
		add(fullFriendUserID, id)
	}

	var cards []int64
	for id, count := range remaining {
		cards = append(cards, slices.Repeat([]int64{int64(id)}, int(count))...)
	}
	last := int64(len(cards)) - 1
	for pair := range slices.Chunk(random.Sample(random.New(random.StreamFriendPair), 0, last, last+1), 2) {
		if len(pair) < 2 {
			break
		}
		a, b := cards[pair[0]], cards[pair[1]]
		// テストに使う人どうしも、同じ理由でフレンドにしない
		if a == b || (a <= lastReservedUserID && b <= lastReservedUserID) {
			continue
		}
		add(a, b)
	}

	slices.SortFunc(friendships, func(a, b friendship) int {
		return cmp.Or(cmp.Compare(a.userID, b.userID), cmp.Compare(a.friendUserID, b.friendUserID))
	})
	return slices.Compact(friendships)
}
