// Package user は、固定のシードの乱数から、ユーザーのデータの SQL を作る。
package user

import (
	"fmt"
	"io"
	"path/filepath"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/sqlfile"
)

// FileName は、ユーザーの SQL のファイル名。
const FileName = "users.sql"

// Output は、data のアイテムやクエストを指すユーザーの SQL を返す。
// 指せる行が data に足りなければ、誤りを返す。
func Output(data schema.Dataset, outputDir string) (sqlfile.File, error) {
	c, err := newCatalog(data)
	if err != nil {
		return sqlfile.File{}, err
	}
	return sqlfile.File{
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
		// 番号を指定して入れても、自動で振る番号は進まない。
		// 次に足す行が重複しないように進める
		_, err = fmt.Fprintf(w, "\nSELECT setval(pg_get_serial_sequence('%s', '%s'), %d);\n", t.table.Name, t.identity, last.Integer(t.identity))
		if err != nil {
			return fmt.Errorf("%s の続きの番号を書けない: %w", t.table.Name, err)
		}
	}
	return nil
}
