package source

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func TestCSVと表が対応しない(t *testing.T) {
	dir := testutil.CopyMaster(t)
	if err := os.Remove(filepath.Join(dir, "events.csv")); err != nil {
		t.Fatal(err)
	}
	testutil.WriteFile(t, filepath.Join(dir, "unknown.csv"), "id\n")
	testutil.AssertRejected(t, readError, dir, []string{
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
	sources, errs := readSources(testutil.MasterDir)
	if len(errs) > 0 {
		t.Fatal(errs)
	}
	if len(sources) != len(schema.SourceTables) {
		t.Fatalf("got %d 個, want %d 個", len(sources), len(schema.SourceTables))
	}
	for i := 1; i < len(sources); i++ {
		if sources[i-1].name >= sources[i].name {
			t.Errorf("%s が %s より前にある", sources[i-1].name, sources[i].name)
		}
	}
}

// readError は、dir の CSV を読み、誤りを返す。
func readError(dir string) error {
	_, _, err := Read(dir)
	return err
}
