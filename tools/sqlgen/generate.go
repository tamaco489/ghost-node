package main

import (
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/master"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/source"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/sqlfile"
	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/user"
)

// generate は、masterDir の CSV を検査する。
// outputDir には、master.sql、shared.sql、users.sql を書く。
// 1 つでも誤りがあれば、すべての誤りを返し、どれも書き換えない。
func generate(masterDir, outputDir string) error {
	data, version, err := source.Read(masterDir)
	if err != nil {
		return err
	}
	users, err := user.Output(data, outputDir)
	if err != nil {
		return err
	}
	return sqlfile.ReplaceFiles([]sqlfile.File{
		master.Output(data, version, outputDir),
		master.SharedOutput(data, outputDir),
		users,
	})
}
