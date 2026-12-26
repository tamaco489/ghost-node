package source

import (
	"bytes"
	"encoding/csv"
	"errors"
	"fmt"
	"io"
	"slices"
	"strings"
	"unicode/utf8"

	"github.com/tamaco489/ghost-node/tools/sqlgen/internal/schema"
)

// parseTable は、CSV を読み、列ごとに型に直す。
// 誤りがあっても、読めた行は返す。ほかの行と、ほかの表の誤りも、続けて探すため。
// ヘッダーまでに誤りがあれば、行を読めないので nil を返す。
func parseTable(t schema.Table, data []byte) ([]schema.Row, []error) {
	file := t.FileName()
	if errs := checkEncoding(file, data); len(errs) > 0 {
		return nil, errs
	}

	reader := csv.NewReader(bytes.NewReader(data))
	// 列の数は、場所と一緒に報告するため、自分で確かめる
	reader.FieldsPerRecord = -1

	names := t.ColumnNames()
	if errs := checkBlankLines(file, data, reader.InputOffset()); len(errs) > 0 {
		return nil, errs
	}
	header, err := reader.Read()
	if err != nil {
		return nil, []error{syntaxProblem(file, fmt.Errorf("ヘッダーを読めない: %w", err))}
	}
	if !slices.Equal(header, names) {
		return nil, []error{fmt.Errorf("%s:1: ヘッダーが %q ではない: %q", file, strings.Join(names, ","), strings.Join(header, ","))}
	}

	rows := []schema.Row{}
	var errs []error
	for {
		errs = append(errs, checkBlankLines(file, data, reader.InputOffset())...)
		record, err := reader.Read()
		if errors.Is(err, io.EOF) {
			return rows, errs
		}
		if err != nil {
			errs = append(errs, syntaxProblem(file, err))
			continue
		}
		if len(record) != len(names) {
			line, _ := reader.FieldPos(0)
			errs = append(errs, fmt.Errorf("%s:%d: 列の数が %d ではない: %d", file, line, len(names), len(record)))
			continue
		}
		r := schema.Row{File: file, Values: map[string]any{}, Lines: map[string]int{}}
		for i, c := range t.Columns {
			r.Lines[c.Name], _ = reader.FieldPos(i)
			value, err := parseCell(c, record[i])
			if err != nil {
				errs = append(errs, schema.Problem(file, r.Lines[c.Name], c.Name, err))
				continue
			}
			r.Values[c.Name] = value
		}
		rows = append(rows, r)
	}
}

func parseCell(c schema.Column, s string) (any, error) {
	if s != "" {
		return c.Parse(s)
	}
	if !c.Nullable {
		return nil, errors.New("空欄にできない")
	}
	return nil, nil
}

// checkBlankLines は、行の始まりの位置 offset から続く空行を探す。
// encoding/csv は空行を黙って読み飛ばすので、1 行を読む前に毎回確かめる。引用符の中の空行は、値なので対象にならない。
func checkBlankLines(file string, data []byte, offset int64) []error {
	var errs []error
	for i := offset; i < int64(len(data)) && data[i] == '\n'; i++ {
		line := bytes.Count(data[:i], []byte("\n")) + 1
		errs = append(errs, fmt.Errorf("%s:%d: 空行がある", file, line))
	}
	return errs
}

// checkEncoding は、encoding/csv がそのまま通すか、黙って直す文字を探す。
func checkEncoding(file string, data []byte) []error {
	var errs []error
	if bytes.HasPrefix(data, []byte("\ufeff")) {
		errs = append(errs, fmt.Errorf("%s:1: BOM が付いている", file))
	}
	line := 0
	for text := range bytes.Lines(data) {
		line++
		if bytes.IndexByte(text, 0) >= 0 {
			errs = append(errs, fmt.Errorf("%s:%d: NUL がある", file, line))
		}
		if bytes.IndexByte(text, '\r') >= 0 {
			errs = append(errs, fmt.Errorf("%s:%d: CR がある (改行は LF にする)", file, line))
		}
		if !utf8.Valid(text) {
			errs = append(errs, fmt.Errorf("%s:%d: UTF-8 として正しくない", file, line))
		}
	}
	return errs
}

func syntaxProblem(file string, err error) error {
	parseErr, ok := errors.AsType[*csv.ParseError](err)
	if !ok {
		return fmt.Errorf("%s:1: %w", file, err)
	}
	return fmt.Errorf("%s:%d: CSV として読めない: %w", file, parseErr.Line, parseErr.Err)
}
