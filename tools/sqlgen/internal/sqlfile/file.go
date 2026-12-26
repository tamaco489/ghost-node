// Package sqlfile は、値を引用して INSERT の文を作り、ファイルを置き換える。
package sqlfile

import (
	"bufio"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
)

// File は、書き出すファイル。
type File struct {
	Path  string
	Write func(io.Writer) error
}

// ReplaceFiles は、outputs のファイルを、write が書いた内容で置き換える。
// 途中で切れた SQL も、文の切れ目なら投入できてしまう。
// そのため、すべてを一時ファイルに書き終えてから、順に名前を変える。
// 書いている間に失敗したら、どのファイルも前のまま残る。
//
// 名前を変えるところは、まとめて元に戻せない。
// 1 つ目を置き換えたあとに 2 つ目が失敗したとする。
// このとき、1 つ目は新しく、2 つ目は前のまま残る。
// どちらも途中で切れてはいない。
// 同じ入力で生成し直せば、そろう。
func ReplaceFiles(outputs []File) error {
	temps := make([]string, 0, len(outputs))
	for _, o := range outputs {
		temp, err := writeTemp(o)
		if err != nil {
			return errors.Join(fmt.Errorf("%s を書けない: %w", o.Path, err), removeFiles(temps))
		}
		temps = append(temps, temp)
	}
	for i, o := range outputs {
		if err := os.Rename(temps[i], o.Path); err != nil {
			return errors.Join(fmt.Errorf("%s を置き換えられない (先に %d 個を置き換えた): %w", o.Path, i, err), removeFiles(temps[i:]))
		}
	}
	return nil
}

// writeTemp は、o と同じディレクトリの一時ファイルに書き、その場所を返す。
// 失敗したら、一時ファイルを消す。
func writeTemp(o File) (string, error) {
	dir := filepath.Dir(o.Path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", fmt.Errorf("出力先のディレクトリを作れない: %w", err)
	}
	temp, err := os.CreateTemp(dir, filepath.Base(o.Path)+".*.tmp")
	if err != nil {
		return "", fmt.Errorf("一時ファイルを作れない: %w", err)
	}
	if err := errors.Join(writeAll(temp, o.Write), temp.Close()); err != nil {
		return "", errors.Join(err, os.Remove(temp.Name()))
	}
	return temp.Name(), nil
}

func writeAll(file *os.File, write func(io.Writer) error) error {
	// CreateTemp は持ち主だけが読める権限で作る。
	// コンテナの中の別のユーザーも読むので、広げる
	if err := file.Chmod(0o644); err != nil {
		return err
	}
	w := bufio.NewWriter(file)
	if err := write(w); err != nil {
		return err
	}
	return w.Flush()
}

func removeFiles(paths []string) error {
	var errs []error
	for _, path := range paths {
		errs = append(errs, os.Remove(path))
	}
	return errors.Join(errs...)
}
