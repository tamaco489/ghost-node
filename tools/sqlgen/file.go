package main

import (
	"bufio"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
)

// replaceFile は、write が書いた内容で path を置き換える。失敗したら、前のファイルを残す。
// 途中で切れた SQL も、文の切れ目なら投入できてしまうので、書き終えてから名前を変える。
func replaceFile(path string, write func(io.Writer) error) error {
	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return fmt.Errorf("出力先のディレクトリを作れない: %w", err)
	}
	temp, err := os.CreateTemp(dir, filepath.Base(path)+".*.tmp")
	if err != nil {
		return fmt.Errorf("一時ファイルを作れない: %w", err)
	}
	if err := errors.Join(writeAll(temp, write), temp.Close()); err != nil {
		return errors.Join(fmt.Errorf("%s を書けない: %w", path, err), os.Remove(temp.Name()))
	}
	if err := os.Rename(temp.Name(), path); err != nil {
		return errors.Join(fmt.Errorf("%s を置き換えられない: %w", path, err), os.Remove(temp.Name()))
	}
	return nil
}

func writeAll(file *os.File, write func(io.Writer) error) error {
	// CreateTemp は持ち主だけが読める権限で作る。コンテナの中の別のユーザーも読むので、広げる
	if err := file.Chmod(0o644); err != nil {
		return err
	}
	w := bufio.NewWriter(file)
	if err := write(w); err != nil {
		return err
	}
	return w.Flush()
}
