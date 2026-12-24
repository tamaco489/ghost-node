package main

import (
	"errors"
	"fmt"
	"io"
	"path/filepath"
	"slices"
)

const masterFileName = "master.sql"

// generateMaster は、masterDir の CSV を検査し、outputDir に master.sql を書く。
// 1 つでも誤りがあれば、すべての誤りを返し、何も書かない。
func generateMaster(masterDir, outputDir string) error {
	sources, errs := readSources(masterDir)
	data, loadErrs := loadMaster(sources)
	if err := errors.Join(append(errs, loadErrs...)...); err != nil {
		return err
	}
	version := masterVersion(sources)
	return replaceFile(filepath.Join(outputDir, masterFileName), func(w io.Writer) error {
		return writeMaster(w, data, version)
	})
}

func loadMaster(sources []source) (dataset, []error) {
	data := dataset{}
	var errs []error
	for _, t := range masterTables {
		i := slices.IndexFunc(sources, func(s source) bool { return s.name == t.fileName() })
		if i < 0 {
			continue
		}
		rows, parseErrs := parseTable(t, sources[i].data)
		errs = append(errs, parseErrs...)
		if rows == nil {
			continue
		}
		data[t.name] = rows
		errs = append(errs, checkRows(t, rows)...)
	}
	return data, append(errs, checkRelations(data)...)
}

func writeMaster(w io.Writer, data dataset, version string) error {
	if _, err := io.WriteString(w, "-- tools/sqlgen が db/master/ の CSV から生成したファイル。直接編集しない。\n"); err != nil {
		return err
	}
	for _, t := range masterTables {
		if err := writeInserts(w, t, data[t.name]); err != nil {
			return err
		}
	}
	value, err := literal(version)
	if err != nil {
		return err
	}
	// 投入の日時は、投入するときに psql の -v loaded_at=... で渡す
	_, err = fmt.Fprintf(w, "\nINSERT INTO %s (%s, %s) VALUES (%s, :'%s');\n", tableMasterMeta, colVersion, colLoadedAt, value, colLoadedAt)
	return err
}
