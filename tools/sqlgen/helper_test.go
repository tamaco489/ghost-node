package main

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

const testMasterDir = "testdata/master"

// edit は、CSV の中の 1 か所を書き換える。
type edit struct {
	file string
	old  string
	new  string
}

// invalidCase は、正しい CSV を edits で書き換えたときの、誤りの全文。
type invalidCase struct {
	edits []edit
	want  []string
}

func copyMaster(t *testing.T, edits ...edit) string {
	t.Helper()
	dir := t.TempDir()
	if err := os.CopyFS(dir, os.DirFS(testMasterDir)); err != nil {
		t.Fatal(err)
	}
	for _, e := range edits {
		path := filepath.Join(dir, e.file)
		text := readFile(t, path)
		if n := strings.Count(text, e.old); n != 1 {
			t.Fatalf("%s の %q が 1 か所ではない: %d", e.file, e.old, n)
		}
		writeFile(t, path, strings.Replace(text, e.old, e.new, 1))
	}
	return dir
}

func readFile(t *testing.T, path string) string {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return string(data)
}

func writeFile(t *testing.T, path, text string) {
	t.Helper()
	if err := os.WriteFile(path, []byte(text), 0o644); err != nil {
		t.Fatal(err)
	}
}

func fileNames(t *testing.T, dir string) []string {
	t.Helper()
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatal(err)
	}
	names := make([]string, 0, len(entries))
	for _, e := range entries {
		names = append(names, e.Name())
	}
	return names
}

func runInvalidCases(t *testing.T, cases map[string]invalidCase) {
	t.Helper()
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			assertRejected(t, copyMaster(t, c.edits...), c.want)
		})
	}
}

// assertRejected は、want の誤りだけを返し、前に生成したファイルがどちらも変わらないことを確かめる。
func assertRejected(t *testing.T, masterDir string, want []string) {
	t.Helper()
	outputDir := t.TempDir()
	names := []string{masterFileName, usersFileName}
	for _, name := range names {
		writeFile(t, filepath.Join(outputDir, name), "前の内容")
	}

	err := generate(masterDir, outputDir)
	if err == nil {
		t.Fatal("誤りのある CSV で成功した")
	}
	if got := strings.Split(err.Error(), "\n"); !slices.Equal(got, want) {
		t.Errorf("誤りが違う\ngot:\n%s\nwant:\n%s", strings.Join(got, "\n"), strings.Join(want, "\n"))
	}
	for _, name := range names {
		if got := readFile(t, filepath.Join(outputDir, name)); got != "前の内容" {
			t.Errorf("前に生成した %s が変わった: %q", name, got)
		}
	}
	if got := fileNames(t, outputDir); !slices.Equal(got, names) {
		t.Errorf("余分なファイルが残った: %q", got)
	}
}
