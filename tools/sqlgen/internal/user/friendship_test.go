package user

import (
	"testing"
)

func TestFriendshipsは両方向の行がそろう(t *testing.T) {
	friendships := generateFriendships()
	found := make(map[friendship]bool, len(friendships))
	for _, f := range friendships {
		if f.userID == f.friendUserID {
			t.Fatalf("自分とフレンドになっている: %v", f)
		}
		found[f] = true
	}
	if len(found) != len(friendships) {
		t.Errorf("重複がある: %d 行のうち %d 行", len(friendships), len(friendships)-len(found))
	}
	for _, f := range friendships {
		if !found[friendship{f.friendUserID, f.userID}] {
			t.Fatalf("逆の向きの行がない: %v", f)
		}
	}
}

func TestFriendshipsの人数(t *testing.T) {
	counts := countByUser(t, friendshipsTable())
	assertFixedCounts(t, counts, 1, 1, 50)
	distribution := map[int64]int{}
	for _, n := range counts[2:] {
		distribution[int64(n)]++
	}
	assertUniform(t, distribution, 0, 20)
}

func TestFriendshipsはテストに使う人どうしにない(t *testing.T) {
	for _, f := range generateFriendships() {
		if f.userID <= 1000 && f.friendUserID <= 1000 {
			t.Fatalf("テストに使う人どうしがフレンドになっている: %v", f)
		}
	}
}
