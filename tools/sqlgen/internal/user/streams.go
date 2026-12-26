package user

import "github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"

// 値を決める項目ごとの、乱数の列の番号。
// 使った番号は変えず、別の項目に使い回さない。
const (
	streamUserLowLevel  random.Stream = 1 // レベルの低い半分に入る人
	streamUserLevel     random.Stream = 2
	streamUserCreatedAt random.Stream = 3
	streamUserExpired   random.Stream = 4 // トークンの期限が切れている人

	streamWalletNoPaidGems random.Stream = 5 // 有償ジェムが 0 の人
	streamWalletPaidGems   random.Stream = 6
	streamWalletFreeGems   random.Stream = 7
	streamWalletCoins      random.Stream = 8

	streamStaminaOver      random.Stream = 9 // スタミナが最大を超えている人
	streamStaminaCurrent   random.Stream = 10
	streamStaminaUpdatedAt random.Stream = 11

	streamInventoryCount      random.Stream = 12
	streamInventoryItem       random.Stream = 13
	streamInventoryQuantity   random.Stream = 14
	streamInventoryAcquiredAt random.Stream = 15

	streamPresentCount     random.Stream = 16
	streamPresentReward    random.Stream = 17
	streamPresentItem      random.Stream = 18
	streamPresentQuantity  random.Stream = 19
	streamPresentMessage   random.Stream = 20
	streamPresentCreatedAt random.Stream = 21
	streamPresentExpiresAt random.Stream = 22

	streamQuestProgressUser      random.Stream = 23 // 進行中のクエストを持つ人
	streamQuestProgressQuest     random.Stream = 24
	streamQuestProgressStartedAt random.Stream = 25

	streamHistoryCount     random.Stream = 26
	streamHistoryType      random.Stream = 27
	streamHistorySummary   random.Stream = 28
	streamHistoryCreatedAt random.Stream = 29

	streamFriendCount random.Stream = 30
	streamFriendFixed random.Stream = 31 // フレンドの数を決めた人の相手
	streamFriendPair  random.Stream = 32

	streamRankingUser       random.Stream = 33 // ランキングの初期の参加者
	streamRankingScore      random.Stream = 34
	streamRankingAchievedAt random.Stream = 35
)
