package main

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"slices"
)

// マスターのバージョンの文字数
const versionLength = 12

// source は、CSV のファイルの名前と中身。
type source struct {
	name string
	data []byte
}

// readSources は、dir の CSV をファイル名の順に読む。表と 1 対 1 で対応していなければ誤りにする。
// 対応する表のない CSV を無視すると、SQL に入らない内容でバージョンが変わる。
func readSources(dir string) ([]source, []error) {
	paths, err := filepath.Glob(filepath.Join(dir, "*.csv"))
	if err != nil {
		return nil, []error{fmt.Errorf("CSV を探せない: %w", err)}
	}
	slices.Sort(paths)

	var sources []source
	var errs []error
	for _, path := range paths {
		name := filepath.Base(path)
		if !slices.ContainsFunc(sourceTables, func(t table) bool { return t.fileName() == name }) {
			errs = append(errs, fmt.Errorf("%s: 対応する表がない", name))
			continue
		}
		data, err := os.ReadFile(path)
		if err != nil {
			errs = append(errs, fmt.Errorf("%s: 読めない: %w", name, err))
			continue
		}
		sources = append(sources, source{name: name, data: data})
	}
	for _, t := range sourceTables {
		if !slices.Contains(paths, filepath.Join(dir, t.fileName())) {
			errs = append(errs, fmt.Errorf("%s: ファイルがない", t.fileName()))
		}
	}
	return sources, errs
}

// masterVersion は、CSV をファイル名の順につなげた SHA-256 の、16 進の先頭を返す。
func masterVersion(sources []source) string {
	hash := sha256.New()
	for _, s := range sources {
		hash.Write(s.data) // hash.Hash の Write は、エラーを返さない
	}
	return hex.EncodeToString(hash.Sum(nil))[:versionLength]
}
