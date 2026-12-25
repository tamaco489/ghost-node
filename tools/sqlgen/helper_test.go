package main

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"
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

// assertRejected は、want の誤りだけを返し、前に生成したファイルがどれも変わらないことを確かめる。
func assertRejected(t *testing.T, masterDir string, want []string) {
	t.Helper()
	outputDir := t.TempDir()
	names := []string{masterFileName, sharedFileName, usersFileName}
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

func testData(t *testing.T) dataset {
	t.Helper()
	data, _, err := readMaster(testMasterDir)
	if err != nil {
		t.Fatal(err)
	}
	return data
}

func testCatalog(t *testing.T) catalog {
	t.Helper()
	c, err := newCatalog(testData(t))
	if err != nil {
		t.Fatal(err)
	}
	return c
}

// countByUser は、1 人ずつの行の数を、番号で引けるように返す。行のない人は 0 になる。0 番は使わない。
func countByUser(t *testing.T, u userTable) []int {
	t.Helper()
	counts := make([]int, 50001)
	for r := range u.rows {
		id := r.integer(colUserID)
		if id < 1 || id > 50000 {
			t.Fatalf("ユーザー %d はいない", id)
		}
		counts[id]++
	}
	return counts
}

// assertUniform は、low から high までの値がすべて出て、どれも平均の 3/4〜5/4 の回数に入ることを確かめる。
func assertUniform(t *testing.T, counts map[int64]int, low, high int64) {
	t.Helper()
	total := 0
	for value, n := range counts {
		if value < low || value > high {
			t.Errorf("範囲の外の値がある: %d が %d 回", value, n)
		}
		total += n
	}
	mean := total / int(high-low+1)
	for value := low; value <= high; value++ {
		if n := counts[value]; n < mean*3/4 || n > mean*5/4 {
			t.Errorf("%d が偏っている: %d 回 (平均 %d 回)", value, n, mean)
		}
	}
}

// assertPastTimes は、すべての行の column が、2026-01-01 から 2026-11-30 までの各月に散らばることを確かめる。
func assertPastTimes(t *testing.T, u userTable, column string) {
	t.Helper()
	from := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	until := time.Date(2026, 12, 1, 0, 0, 0, 0, time.UTC)
	months := map[int64]int{}
	for r := range u.rows {
		at, _ := r.values[column].(time.Time)
		if at.Before(from) || !at.Before(until) {
			t.Fatalf("%s が範囲の外にある: %v", column, r.values)
		}
		months[int64(at.UTC().Month())]++
	}
	assertUniform(t, months, 1, 11)
}

// assertFixedCounts は、low から high までの人だけが、ちょうど want 行を持つことを確かめる。
func assertFixedCounts(t *testing.T, counts []int, low, high, want int) {
	t.Helper()
	for id, n := range counts {
		if (n == want) != (low <= id && id <= high) {
			t.Errorf("ユーザー %d の行の数が違う: %d", id, n)
		}
	}
}
