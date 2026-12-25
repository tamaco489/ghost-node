package main

import (
	"crypto/sha256"
	"encoding/hex"
	"io"
	"os"
	"path/filepath"
	"slices"
	"testing"
)

func TestGenerateは2回とも同じファイルを出す(t *testing.T) {
	names := []string{masterFileName, sharedFileName, usersFileName}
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
		if fileHash(t, filepath.Join(first, name)) != fileHash(t, filepath.Join(second, name)) {
			t.Errorf("%s の 2 回目の出力が 1 回目と違う", name)
		}
	}
}

// fileHash は、大きいファイルをメモリに載せずに比べるためのハッシュを返す。
func fileHash(t *testing.T, path string) string {
	t.Helper()
	file, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	hash := sha256.New()
	if _, err := io.Copy(hash, file); err != nil {
		t.Fatal(err)
	}
	if err := file.Close(); err != nil {
		t.Fatal(err)
	}
	return hex.EncodeToString(hash.Sum(nil))
}
