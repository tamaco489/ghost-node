package main

// generate は、masterDir の CSV を検査し、outputDir に master.sql、shared.sql、users.sql を書く。
// 1 つでも誤りがあれば、すべての誤りを返し、どれも書き換えない。
func generate(masterDir, outputDir string) error {
	data, version, err := readMaster(masterDir)
	if err != nil {
		return err
	}
	users, err := usersOutput(data, outputDir)
	if err != nil {
		return err
	}
	return replaceFiles([]output{
		masterOutput(data, version, outputDir),
		sharedOutput(data, outputDir),
		users,
	})
}
