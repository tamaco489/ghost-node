package user

import (
	"fmt"
	"io"
	"iter"
	"math/rand/v2"
	"path/filepath"
	"slices"
	"time"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/random"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/sqlfile"
)

// FileName は、ユーザーの SQL のファイル名。
const FileName = "users.sql"

// userTable は、CSV を読まずに生成する表。table の列の順番は db/schema/users.sql と同じにする。
type userTable struct {
	table    schema.Table
	identity string // 番号を自動で振る列。なければ空にする
	// 主キーの順に、1 行ずつ作って返す。行が多いので、全部をメモリに載せない
	rows iter.Seq[schema.Row]
}

// userTables は、ユーザーのすべての表を、出力の順に返す。
// friend_requests は、初めは 1 行もないので入れない。
func userTables(c catalog) []userTable {
	return []userTable{
		usersTable(),
		walletsTable(),
		staminasTable(),
		loginBonusesTable(),
		inventoriesTable(c),
		presentsTable(c),
		questProgressTable(c),
		historiesTable(c),
		friendshipsTable(),
		rankingInitialScoresTable(),
	}
}

// Output は、data のアイテムやクエストを指すユーザーの SQL を返す。指せる行が data に足りなければ、誤りを返す。
func Output(data schema.Dataset, outputDir string) (sqlfile.Output, error) {
	c, err := newCatalog(data)
	if err != nil {
		return sqlfile.Output{}, err
	}
	return sqlfile.Output{
		Path:  filepath.Join(outputDir, FileName),
		Write: func(w io.Writer) error { return writeUserTables(w, userTables(c)) },
	}, nil
}

func writeUserTables(w io.Writer, tables []userTable) error {
	if _, err := io.WriteString(w, "-- tools/sqlgen が生成したファイル。直接編集しない。\n"); err != nil {
		return err
	}
	for _, t := range tables {
		last, err := sqlfile.WriteOrderedInserts(w, t.table, t.rows)
		if err != nil {
			return err
		}
		if t.identity == "" || last.Values == nil {
			continue
		}
		// 番号を指定して入れても、自動で振る番号は進まない。次に足す行が重複しないように進める
		_, err = fmt.Fprintf(w, "\nSELECT setval(pg_get_serial_sequence('%s', '%s'), %d);\n", t.table.Name, t.identity, last.Integer(t.identity))
		if err != nil {
			return fmt.Errorf("%s の続きの番号を書けない: %w", t.table.Name, err)
		}
	}
	return nil
}

// randomCount は、id の人が持つ行の数を、low 以上 high 以下から選ぶ。fixed にある人は、決めた数にする。
func randomCount(r *rand.Rand, id, low, high int64, fixed map[int64]int64) int64 {
	n := random.Between(r, low, high)
	if count, ok := fixed[id]; ok {
		return count
	}
	return n
}

func randomPastTime(r *rand.Rand) time.Time {
	return time.Unix(random.Between(r, createdFrom.Unix(), createdUntil.Unix()), 0)
}

// randomPastTimes は、count 個の日時を古い順に返す。1 人の行の番号を、古い順に振るために使う。
func randomPastTimes(r *rand.Rand, count int64) []time.Time {
	times := make([]time.Time, 0, count)
	for range count {
		times = append(times, randomPastTime(r))
	}
	slices.SortFunc(times, time.Time.Compare)
	return times
}

// randomUserSet は、全員の中から、ちょうど count 人を選ぶ。
func randomUserSet(s random.Stream, count int64) map[int64]bool {
	set := make(map[int64]bool, count)
	for _, id := range random.Sample(random.New(s), 1, userCount, count) {
		set[id] = true
	}
	return set
}
