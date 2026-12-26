package schema

// SharedTables は、複数のユーザーが取り合う行のうち、初期値を CSV で持つ表。
// CSV には初期値だけを書く。
// 実行中に変わる列は internal/master の sharedOutputTables で足す。
var SharedTables = []Table{
	{
		Name: TableRaids,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: ColName, Parse: parseText},
			{Name: ColInitialMaxHP, Parse: parseBigint},
		},
		Key:    []string{ColID},
		checks: []check{atLeast(ColInitialMaxHP, 1)},
	},
	{
		Name: TableGuilds,
		Columns: []Column{
			{Name: ColID, Parse: parseBigint},
			{Name: ColName, Parse: parseText},
			{Name: ColCapacity, Parse: parseInt},
			{Name: ColInitialSharedCoins, Parse: parseBigint},
		},
		Key: []string{ColID},
		checks: []check{
			atLeast(ColCapacity, 1),
			atLeast(ColInitialSharedCoins, 0),
		},
	},
}
