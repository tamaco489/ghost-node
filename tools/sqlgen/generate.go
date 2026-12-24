package main

// generate は、masterDir の CSV を検査し、outputDir に master.sql と users.sql を書く。
// 1 つでも誤りがあれば、すべての誤りを返し、どちらも書き換えない。
func generate(masterDir, outputDir string) error {
	master, err := masterOutput(masterDir, outputDir)
	if err != nil {
		return err
	}
	return replaceFiles([]output{master, usersOutput(outputDir)})
}
