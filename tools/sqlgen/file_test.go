package main

import (
	"errors"
	"io"
	"os"
	"path/filepath"
	"slices"
	"testing"
)

func TestReplaceFile(t *testing.T) {
	path := filepath.Join(t.TempDir(), "generated", "a.sql")
	for _, text := range []string{"1 回目", "2 回目"} {
		err := replaceFile(path, func(w io.Writer) error {
			_, err := io.WriteString(w, text)
			return err
		})
		if err != nil {
			t.Fatal(err)
		}
		if got := readFile(t, path); got != text {
			t.Errorf("got %q, want %q", got, text)
		}
	}
	info, err := os.Stat(path)
	if err != nil {
		t.Fatal(err)
	}
	if got := info.Mode().Perm(); got != 0o644 {
		t.Errorf("権限が 644 ではない: %o", got)
	}
}

func TestReplaceFileは失敗したら前のファイルを残す(t *testing.T) {
	errWrite := errors.New("途中の失敗")
	cases := map[string]struct {
		prepare func(t *testing.T, path string)
		write   error
	}{
		"書いている途中で失敗": {
			prepare: func(t *testing.T, path string) { writeFile(t, path, "前の内容") },
			write:   errWrite,
		},
		"名前を変えられない": {
			prepare: func(t *testing.T, path string) {
				if err := os.Mkdir(path, 0o755); err != nil {
					t.Fatal(err)
				}
			},
		},
	}
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			dir := t.TempDir()
			path := filepath.Join(dir, "a.sql")
			c.prepare(t, path)
			err := replaceFile(path, func(w io.Writer) error {
				_, err := io.WriteString(w, "新しい内容")
				return errors.Join(err, c.write)
			})
			if err == nil {
				t.Fatal("成功した")
			}
			if c.write != nil && !errors.Is(err, c.write) {
				t.Errorf("元の誤りを包んでいない: %v", err)
			}
			if got := fileNames(t, dir); !slices.Equal(got, []string{"a.sql"}) {
				t.Errorf("余分なファイルが残った: %q", got)
			}
			if c.write != nil && readFile(t, path) != "前の内容" {
				t.Error("前のファイルが変わった")
			}
		})
	}
}
