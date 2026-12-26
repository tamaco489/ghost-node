package master

import (
	"regexp"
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

func outputText(t *testing.T, o sqlfile.Output) string {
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

func TestCSVを1文字変えるとバージョンが変わる(t *testing.T) {
	version := regexp.MustCompile(`INSERT INTO master_meta \(version, loaded_at\) VALUES \('([0-9a-f]{12})', :'loaded_at'\);\n$`)
	find := func(sql string) string {
		match := version.FindStringSubmatch(sql)
		if match == nil {
			t.Fatalf("master_meta の行がない:\n%s", sql)
		}
		return match[1]
	}
	before := find(generateMasterSQL(t, testutil.MasterDir))
	cases := map[string]testutil.Edit{
		"マスター":   {File: "products.csv", Old: "gems_2,2", New: "gems_2,3"},
		"共有の初期値": {File: "guilds.csv", Old: "30,0", New: "30,1"},
	}
	for name, e := range cases {
		t.Run(name, func(t *testing.T) {
			if after := find(generateMasterSQL(t, testutil.CopyMaster(t, e))); before == after {
				t.Errorf("バージョンが変わらない: %s", before)
			}
		})
	}
}

func Test引用符の中の空行は値として読む(t *testing.T) {
	got := generateMasterSQL(t, testutil.CopyMaster(t, testutil.Edit{File: "quests.csv", Old: "はじまりの森", New: "\"\n森\n\n奥\n\""}))
	if want := "(1, '\n森\n\n奥\n', 1)"; !strings.Contains(got, want) {
		t.Errorf("%q がない:\n%s", want, got)
	}
}
