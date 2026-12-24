package main

import (
	"flag"
	"path/filepath"
	"regexp"
	"testing"
)

var update = flag.Bool("update", false, "ゴールデンファイルを、今の出力で書き換える")

func generate(t *testing.T, masterDir string) string {
	t.Helper()
	outputDir := filepath.Join(t.TempDir(), "generated")
	if err := generateMaster(masterDir, outputDir); err != nil {
		t.Fatal(err)
	}
	return readFile(t, filepath.Join(outputDir, masterFileName))
}

func TestGenerateMaster(t *testing.T) {
	const golden = "testdata/master.golden.sql"
	got := generate(t, testMasterDir)
	if *update {
		writeFile(t, golden, got)
	}
	if want := readFile(t, golden); got != want {
		t.Errorf("出力がゴールデンファイルと違う\ngot:\n%s\nwant:\n%s", got, want)
	}
	if again := generate(t, testMasterDir); again != got {
		t.Error("2 回目の出力が 1 回目と違う")
	}
}

func TestCSVを1文字変えるとバージョンが変わる(t *testing.T) {
	version := regexp.MustCompile(`INSERT INTO master_meta \(version, loaded_at\) VALUES \('([0-9a-f]{12})', :'loaded_at'\);\n$`)
	find := func(sql string) string {
		match := version.FindStringSubmatch(sql)
		if match == nil {
			t.Fatalf("master_meta の行がない:\n%s", sql)
		}
		return match[1]
	}
	before := find(generate(t, testMasterDir))
	after := find(generate(t, copyMaster(t, edit{"products.csv", "gems_2,2", "gems_2,3"})))
	if before == after {
		t.Errorf("バージョンが変わらない: %s", before)
	}
}
