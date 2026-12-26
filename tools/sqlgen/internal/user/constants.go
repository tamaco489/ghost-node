package user

import "time"

const (
	userCount = 50000
	// 1 からこの番号までは、テストと検証に使う。
	// トークンの期限を切らさない
	lastReservedUserID = 1000
)

// 実行した日によって振る舞いが変わらないように、日時はすべて固定の値にする。
var (
	// 過去の出来事の日時は、この範囲から選ぶ。
	// 開催や販売を続けているかも、この範囲で判定する
	pastFrom  = time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	pastUntil = time.Date(2026, 11, 30, 23, 59, 59, 0, time.UTC)

	// 期限切れの日時は、過去で、どの人の作成の日時よりも後にする
	expiredAt = time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	validAt   = time.Date(2099, 12, 31, 23, 59, 59, 0, time.UTC)
)
