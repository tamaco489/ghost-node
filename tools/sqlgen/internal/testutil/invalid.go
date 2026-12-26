package testutil

import (
	"slices"
	"strings"
	"testing"
)

// InvalidCase は、正しい CSV を Edits で書き換えたときの、誤りの全文。
type InvalidCase struct {
	Edits []Edit
	Want  []string
}

// RunInvalidCases は、書き換えた CSV ごとに、
// check が Want の誤りだけを返すことを確かめる。
func RunInvalidCases(t *testing.T, check func(masterDir string) error, cases map[string]InvalidCase) {
	t.Helper()
	for name, c := range cases {
		t.Run(name, func(t *testing.T) {
			AssertRejected(t, check, CopyMaster(t, c.Edits...), c.Want)
		})
	}
}

// AssertRejected は、check が masterDir に対して、
// want の誤りだけを返すことを確かめる。
func AssertRejected(t *testing.T, check func(masterDir string) error, masterDir string, want []string) {
	t.Helper()
	err := check(masterDir)
	if err == nil {
		t.Fatal("誤りのある CSV で成功した")
	}
	if got := strings.Split(err.Error(), "\n"); !slices.Equal(got, want) {
		t.Errorf("誤りが違う\ngot:\n%s\nwant:\n%s", strings.Join(got, "\n"), strings.Join(want, "\n"))
	}
}
