package master

import (
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/source"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
)

func testData(t *testing.T) schema.Dataset {
	t.Helper()
	data, _, err := source.Read(testutil.MasterDir)
	if err != nil {
		t.Fatal(err)
	}
	return data
}

// readError は、dir の CSV を読み、誤りを返す。
func readError(dir string) error {
	_, _, err := source.Read(dir)
	return err
}
