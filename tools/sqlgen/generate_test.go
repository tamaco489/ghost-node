package main

import (
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/master"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/testutil"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/user"
)

// テスト用の CSV の場所
const masterSource = "testdata/master"

func TestGenerateは3つのファイルを出す(t *testing.T) {
	dir := t.TempDir()
	if err := generate(masterSource, dir); err != nil {
		t.Fatal(err)
	}
	names := []string{master.FileName, master.SharedFileName, user.FileName}
	if got := testutil.FileNames(t, dir); !slices.Equal(got, names) {
		t.Errorf("got %q, want %q", got, names)
	}
}

// 誤りを見つける場所が、CSV の読み込みでも、
// ユーザーのデータの組み立てでも、前に生成したファイルは残る。
func TestGenerateは誤りがあればどれも書き換えない(t *testing.T) {
	cases := map[string]struct {
		edit testutil.Edit
		// 誤りに含まれる文。意図した経路で失敗したことを確かめる
		want string
	}{
		"CSV の誤り": {
			edit: testutil.Edit{File: "quests.csv", Old: "森,1", New: "森,0"},
			want: "quests.csv:2:stamina_cost:",
		},
		"ユーザーのデータが指す行がない": {
			edit: testutil.Edit{File: "events.csv", Old: "ranking", New: "raid"},
			want: "events.csv: ユーザーのデータが指す行がない",
		},
	}
	names := []string{master.FileName, master.SharedFileName, user.FileName}
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			outputDir := t.TempDir()
			for _, file := range names {
				testutil.WriteFile(t, filepath.Join(outputDir, file), "前の内容")
			}
			err := generate(testutil.CopyDir(t, masterSource, c.edit), outputDir)
			if err == nil {
				t.Fatal("誤りのある CSV で成功した")
			}
			if !strings.Contains(err.Error(), c.want) {
				t.Errorf("誤りに %q がない: %v", c.want, err)
			}
			for _, file := range names {
				if got := testutil.ReadFile(t, filepath.Join(outputDir, file)); got != "前の内容" {
					t.Errorf("前に生成した %s が変わった: %q", file, got)
				}
			}
			if got := testutil.FileNames(t, outputDir); !slices.Equal(got, names) {
				t.Errorf("余分なファイルが残った: %q", got)
			}
		})
	}
}
