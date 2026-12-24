package main

import (
	"flag"
	"regexp"
	"strings"
	"testing"
)

var update = flag.Bool("update", false, "ゴールデンファイルを、今の出力で書き換える")

func generateMasterSQL(t *testing.T, masterDir string) string {
	t.Helper()
	master, err := masterOutput(masterDir, "")
	if err != nil {
		t.Fatal(err)
	}
	var b strings.Builder
	if err := master.write(&b); err != nil {
		t.Fatal(err)
	}
	return b.String()
}

// assertGolden は、got がゴールデンファイルと同じことを確かめる。
func assertGolden(t *testing.T, path, got string) {
	t.Helper()
	if *update {
		writeFile(t, path, got)
	}
	if want := readFile(t, path); got != want {
		t.Errorf("出力がゴールデンファイルと違う\ngot:\n%s\nwant:\n%s", got, want)
	}
}

func TestWriteMaster(t *testing.T) {
	assertGolden(t, "testdata/master.golden.sql", generateMasterSQL(t, testMasterDir))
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
	before := find(generateMasterSQL(t, testMasterDir))
	after := find(generateMasterSQL(t, copyMaster(t, edit{"products.csv", "gems_2,2", "gems_2,3"})))
	if before == after {
		t.Errorf("バージョンが変わらない: %s", before)
	}
}
