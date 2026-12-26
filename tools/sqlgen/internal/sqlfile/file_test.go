package sqlfile

import (
	"errors"
	"io"
	"os"
	"path/filepath"
	"slices"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func textOutput(path, text string, writeErr error) Output {
	return Output{Path: path, Write: func(w io.Writer) error {
		_, err := io.WriteString(w, text)
		return errors.Join(err, writeErr)
	}}
}

func TestReplaceFiles(t *testing.T) {
	dir := filepath.Join(t.TempDir(), "generated")
	first, second := filepath.Join(dir, "a.sql"), filepath.Join(dir, "b.sql")
	for _, text := range []string{"1 回目", "2 回目"} {
		if err := ReplaceFiles([]Output{textOutput(first, text, nil), textOutput(second, text, nil)}); err != nil {
			t.Fatal(err)
		}
		for _, path := range []string{first, second} {
			if got := testutil.ReadFile(t, path); got != text {
				t.Errorf("%s: got %q, want %q", path, got, text)
			}
			info, err := os.Stat(path)
			if err != nil {
				t.Fatal(err)
			}
			if got := info.Mode().Perm(); got != 0o644 {
				t.Errorf("%s の権限が 644 ではない: %o", path, got)
			}
		}
	}
}

func TestReplaceFilesは書けなければどれも置き換えない(t *testing.T) {
	errWrite := errors.New("途中の失敗")
	cases := map[string]struct{ first, second error }{
		"1 つ目を書けない": {first: errWrite},
		"2 つ目を書けない": {second: errWrite},
	}
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			dir := t.TempDir()
			first, second := filepath.Join(dir, "a.sql"), filepath.Join(dir, "b.sql")
			testutil.WriteFile(t, first, "前の内容")
			testutil.WriteFile(t, second, "前の内容")
			err := ReplaceFiles([]Output{textOutput(first, "新しい内容", c.first), textOutput(second, "新しい内容", c.second)})
			if !errors.Is(err, errWrite) {
				t.Errorf("元の誤りを包んでいない: %v", err)
			}
			for _, path := range []string{first, second} {
				if got := testutil.ReadFile(t, path); got != "前の内容" {
					t.Errorf("%s が変わった: %q", path, got)
				}
			}
			if got := testutil.FileNames(t, dir); !slices.Equal(got, []string{"a.sql", "b.sql"}) {
				t.Errorf("余分なファイルが残った: %q", got)
			}
		})
	}
}

func TestReplaceFilesは名前を変えられなければ一時ファイルを消す(t *testing.T) {
	dir := t.TempDir()
	first, second := filepath.Join(dir, "a.sql"), filepath.Join(dir, "b.sql")
	// ファイルの名前を、ディレクトリの名前には変えられない
	if err := os.Mkdir(second, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := ReplaceFiles([]Output{textOutput(first, "新しい内容", nil), textOutput(second, "新しい内容", nil)}); err == nil {
		t.Fatal("成功した")
	}
	if got := testutil.ReadFile(t, first); got != "新しい内容" {
		t.Errorf("1 つ目の内容が違う: %q", got)
	}
	if got := testutil.FileNames(t, dir); !slices.Equal(got, []string{"a.sql", "b.sql"}) {
		t.Errorf("余分なファイルが残った: %q", got)
	}
}

func TestWriteAllはFlushの失敗を返す(t *testing.T) {
	path := filepath.Join(t.TempDir(), "a.sql")
	testutil.WriteFile(t, path, "")
	// 読み取り専用で開くと、バッファーへの書き込みは成功し、Flush で初めて失敗する
	file, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer func() {
		if err := file.Close(); err != nil {
			t.Error(err)
		}
	}()
	if err := writeAll(file, textOutput(path, "内容", nil).Write); err == nil {
		t.Error("書けていないのに成功した")
	}
}
