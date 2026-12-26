package testutil

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

// MasterDir は、internal/ の下のパッケージから見た、テスト用の CSV の場所。
const MasterDir = "../../testdata/master"

const (
	// Start は、テスト用の CSV の期間の始まりに使う日時。
	Start = "2000-01-01T00:00:00Z"
	// End は、テスト用の CSV の期間の終わりに使う日時。
	End = "2099-12-31T23:59:59Z"
)

// Edit は、CSV の中の 1 か所を書き換える。
type Edit struct {
	File string
	Old  string
	New  string
}

// InvalidCase は、正しい CSV を Edits で書き換えたときの、誤りの全文。
type InvalidCase struct {
	Edits []Edit
	Want  []string
}

// CopyMaster は、テスト用の CSV を一時ディレクトリに写し、edits で書き換えて、その場所を返す。
func CopyMaster(t *testing.T, edits ...Edit) string {
	t.Helper()
	return CopyDir(t, MasterDir, edits...)
}

// CopyDir は、CopyMaster と同じことを、from の CSV で行う。
func CopyDir(t *testing.T, from string, edits ...Edit) string {
	t.Helper()
	dir := t.TempDir()
	if err := os.CopyFS(dir, os.DirFS(from)); err != nil {
		t.Fatal(err)
	}
	for _, e := range edits {
		path := filepath.Join(dir, e.File)
		text := ReadFile(t, path)
		if n := strings.Count(text, e.Old); n != 1 {
			t.Fatalf("%s の %q が 1 か所ではない: %d", e.File, e.Old, n)
		}
		WriteFile(t, path, strings.Replace(text, e.Old, e.New, 1))
	}
	return dir
}

// ReadFile は、path の中身を返す。
func ReadFile(t *testing.T, path string) string {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return string(data)
}

// WriteFile は、path に text を書く。
func WriteFile(t *testing.T, path, text string) {
	t.Helper()
	if err := os.WriteFile(path, []byte(text), 0o644); err != nil {
		t.Fatal(err)
	}
}

// FileNames は、dir のファイルの名前を返す。
func FileNames(t *testing.T, dir string) []string {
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

// RunInvalidCases は、書き換えた CSV ごとに、check が Want の誤りだけを返すことを確かめる。
func RunInvalidCases(t *testing.T, check func(masterDir string) error, cases map[string]InvalidCase) {
	t.Helper()
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			AssertRejected(t, check, CopyMaster(t, c.Edits...), c.Want)
		})
	}
}

// AssertRejected は、check が masterDir に対して want の誤りだけを返すことを確かめる。
func AssertRejected(t *testing.T, check func(masterDir string) error, masterDir string, want []string) {
	t.Helper()
	err := check(masterDir)
	if err == nil {
		t.Fatal("誤りのある CSV で成功した")
	}
	if got := strings.Split(err.Error(), "\n"); !slices.Equal(got, want) {
		t.Errorf("誤りが違う\ngot:\n%s\nwant:\n%s", strings.Join(got, "\n"), strings.Join(want, "\n"))
	}
}
