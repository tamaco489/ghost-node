// Package testutil は、複数のパッケージのテストで使う補助を持つ。
package testutil

import (
	"os"
	"path/filepath"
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

// CopyMaster は、テスト用の CSV を一時ディレクトリに写し、
// edits で書き換えて、その場所を返す。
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
