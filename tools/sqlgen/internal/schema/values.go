package schema

// 列に入る値の種類と、値の範囲。
const (
	categoryWeapon     = "weapon"
	categoryArmor      = "armor"
	categoryMaterial   = "material"
	categoryConsumable = "consumable"

	RewardItem     = "item"
	RewardFreeGems = "free_gems"
	RewardCoins    = "coins"

	EventRanking     = "ranking"
	eventRaid        = "raid"
	eventLimitedSale = "limited_sale"

	// 確率は万分率で持つ
	ProbabilityTotal = 10000

	// ログインボーナスは、この範囲の日で一巡する
	LoginBonusFirstDay = 1
	LoginBonusLastDay  = 7
)
