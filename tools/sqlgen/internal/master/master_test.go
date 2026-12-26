package master

import (
	"strings"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/source"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/sqlfile"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func generateMasterSQL(t *testing.T, masterDir string) string {
	t.Helper()
	data, version, err := source.Read(masterDir)
	if err != nil {
		t.Fatal(err)
	}
	return outputText(t, Output(data, version, ""))
}

func outputText(t *testing.T, o sqlfile.File) string {
	t.Helper()
	var b strings.Builder
	if err := o.Write(&b); err != nil {
		t.Fatal(err)
	}
	return b.String()
}

func TestWriteMaster(t *testing.T) {
	testutil.AssertGolden(t, "testdata/master.golden.sql", generateMasterSQL(t, testutil.MasterDir))
}
