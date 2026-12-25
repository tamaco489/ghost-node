package main

import (
	"os"
	"path/filepath"
	"testing"
)

func TestCSVと表が対応しない(t *testing.T) {
	dir := copyMaster(t)
	if err := os.Remove(filepath.Join(dir, "events.csv")); err != nil {
		t.Fatal(err)
	}
	writeFile(t, filepath.Join(dir, "unknown.csv"), "id\n")
	assertRejected(t, dir, []string{
		"unknown.csv: 対応する表がない",
		"events.csv: ファイルがない",
	})
}

func TestMasterVersion(t *testing.T) {
	// 値は printf 'abc' | shasum -a 256 と同じ
	got := masterVersion([]source{{name: "1.csv", data: []byte("ab")}, {name: "2.csv", data: []byte("c")}})
	if want := "ba7816bf8f01"; got != want {
		t.Errorf("got %q, want %q", got, want)
	}
}

func TestReadSourcesはファイル名の順に返す(t *testing.T) {
	sources, errs := readSources(testMasterDir)
	if len(errs) > 0 {
		t.Fatal(errs)
	}
	if len(sources) != len(sourceTables) {
		t.Fatalf("got %d 個, want %d 個", len(sources), len(sourceTables))
	}
	for i := 1; i < len(sources); i++ {
		if sources[i-1].name >= sources[i].name {
			t.Errorf("%s が %s より前にある", sources[i-1].name, sources[i].name)
		}
	}
}
