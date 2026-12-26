// Package master は、CSV の行から、マスターと共有の表の SQL を作る。
package master

import (
	"fmt"
	"io"
	"path/filepath"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/sqlfile"
)

// FileName は、マスターの SQL のファイル名。
const FileName = "master.sql"

// Output は、マスターの SQL のファイルを返す。
// version は、CSV の中身から作ったバージョン。
func Output(data schema.Dataset, version, outputDir string) sqlfile.File {
	return sqlfile.File{
		Path:  filepath.Join(outputDir, FileName),
		Write: func(w io.Writer) error { return writeMaster(w, data, version) },
	}
}

func writeMaster(w io.Writer, data schema.Dataset, version string) error {
	if _, err := io.WriteString(w, "-- tools/sqlgen が db/master/ の CSV から生成したファイル。直接編集しない。\n"); err != nil {
		return err
	}
	for _, t := range schema.MasterTables {
		if err := sqlfile.WriteInserts(w, t, data[t.Name]); err != nil {
			return err
		}
	}
	value, err := sqlfile.Literal(version)
	if err != nil {
		return err
	}
	// 投入の日時は、投入するときに psql の -v loaded_at=... で渡す
	_, err = fmt.Fprintf(w, "\nINSERT INTO %s (%s, %s) VALUES (%s, :'%s');\n", schema.TableMasterMeta, schema.ColVersion, schema.ColLoadedAt, value, schema.ColLoadedAt)
	return err
}
