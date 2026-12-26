package testutil

import (
	"flag"
	"testing"
)

var update = flag.Bool("update", false, "ゴールデンファイルを、今の出力で書き換える")

// AssertGolden は、got がゴールデンファイルと同じことを確かめる。
func AssertGolden(t *testing.T, path, got string) {
	t.Helper()
	if *update {
		WriteFile(t, path, got)
	}
	if want := ReadFile(t, path); got != want {
		t.Errorf("出力がゴールデンファイルと違う\ngot:\n%s\nwant:\n%s", got, want)
	}
}
