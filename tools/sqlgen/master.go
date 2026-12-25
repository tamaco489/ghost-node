package main

import (
	"errors"
	"fmt"
	"io"
	"path/filepath"
	"slices"
)

const masterFileName = "master.sql"

// readMaster は、masterDir の CSV を検査し、その行と、マスターのバージョンを返す。
// 1 つでも誤りがあれば、すべての誤りを返す。
func readMaster(masterDir string) (dataset, string, error) {
	sources, errs := readSources(masterDir)
	data, parseErrs := parseSources(sources)
	if err := errors.Join(append(errs, parseErrs...)...); err != nil {
		return nil, "", err
	}
	return data, masterVersion(sources), nil
}

func masterOutput(data dataset, version, outputDir string) output {
	return output{
		path:  filepath.Join(outputDir, masterFileName),
		write: func(w io.Writer) error { return writeMaster(w, data, version) },
	}
}

func parseSources(sources []source) (dataset, []error) {
	data := dataset{}
	var errs []error
	for _, t := range sourceTables {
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
