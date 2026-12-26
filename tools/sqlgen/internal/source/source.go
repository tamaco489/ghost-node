// Package source は、CSV を読んで解析し、表をまたぐ検査をする。
package source

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"slices"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

// マスターのバージョンの文字数
const versionLength = 12

// csvFile は、CSV のファイルの名前と中身。
type csvFile struct {
	name string
	data []byte
}

// readFiles は、dir の CSV をファイル名の順に読む。
// 表と 1 対 1 で対応していなければ誤りにする。
// 対応する表のない CSV を無視すると、SQL に入らない内容でバージョンが変わる。
func readFiles(dir string) ([]csvFile, []error) {
	paths, err := filepath.Glob(filepath.Join(dir, "*.csv"))
	if err != nil {
		return nil, []error{fmt.Errorf("CSV を探せない: %w", err)}
	}
	slices.Sort(paths)

	var files []csvFile
	var errs []error
	for _, path := range paths {
		name := filepath.Base(path)
		if !slices.ContainsFunc(schema.SourceTables, func(t schema.Table) bool { return t.FileName() == name }) {
			errs = append(errs, fmt.Errorf("%s: 対応する表がない", name))
			continue
		}
		data, err := os.ReadFile(path)
		if err != nil {
			errs = append(errs, fmt.Errorf("%s: 読めない: %w", name, err))
			continue
		}
		files = append(files, csvFile{name: name, data: data})
	}
	for _, t := range schema.SourceTables {
		if !slices.Contains(paths, filepath.Join(dir, t.FileName())) {
			errs = append(errs, fmt.Errorf("%s: ファイルがない", t.FileName()))
		}
	}
	return files, errs
}

// masterVersion は、CSV をファイル名の順につなげた SHA-256 の、
// 16 進の先頭を返す。
func masterVersion(files []csvFile) string {
	hash := sha256.New()
	for _, f := range files {
		hash.Write(f.data) // hash.Hash の Write は、エラーを返さない
	}
	return hex.EncodeToString(hash.Sum(nil))[:versionLength]
}

// Read は、masterDir の CSV を検査し、
// その行と、マスターのバージョンを返す。
// 1 つでも誤りがあれば、すべての誤りを返す。
func Read(masterDir string) (schema.Dataset, string, error) {
	files, errs := readFiles(masterDir)
	data, parseErrs := parseFiles(files)
	if err := errors.Join(append(errs, parseErrs...)...); err != nil {
		return nil, "", err
	}
	return data, masterVersion(files), nil
}

func parseFiles(files []csvFile) (schema.Dataset, []error) {
	data := schema.Dataset{}
	var errs []error
	for _, t := range schema.SourceTables {
		i := slices.IndexFunc(files, func(f csvFile) bool { return f.name == t.FileName() })
		if i < 0 {
			continue
		}
		rows, parseErrs := parseTable(t, files[i].data)
		errs = append(errs, parseErrs...)
		if rows == nil {
			continue
		}
		data[t.Name] = rows
		errs = append(errs, schema.CheckRows(t, rows)...)
	}
	return data, append(errs, checkRelations(data)...)
}
