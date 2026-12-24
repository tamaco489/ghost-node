package main

import (
	"path/filepath"
	"slices"
	"testing"
)

func TestGenerateは2回とも同じファイルを出す(t *testing.T) {
	names := []string{masterFileName, usersFileName}
	first, second := t.TempDir(), t.TempDir()
	for _, dir := range []string{first, second} {
		if err := generate(testMasterDir, dir); err != nil {
			t.Fatal(err)
		}
		if got := fileNames(t, dir); !slices.Equal(got, names) {
			t.Fatalf("got %q, want %q", got, names)
		}
	}
	for _, name := range names {
		if readFile(t, filepath.Join(first, name)) != readFile(t, filepath.Join(second, name)) {
			t.Errorf("%s の 2 回目の出力が 1 回目と違う", name)
		}
	}
}
