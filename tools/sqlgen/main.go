// sqlgen は、DB に投入する SQL を生成する。
// マスターと、レイドとギルドの初期値は CSV から作る。
// ユーザーは固定のシードの乱数から作る。
// 直下から go -C tools/sqlgen run . で動かす。
package main

import (
	"fmt"
	"os"
)

// go -C で動かすので、tools/sqlgen/ からの相対パスで書く。
const (
	masterDir    = "../../db/master"
	generatedDir = "../../db/generated"
)

func main() {
	if err := generate(masterDir, generatedDir); err != nil {
		fmt.Fprintf(os.Stderr, "SQL を生成できない\n%v\n", err)
		os.Exit(1)
	}
}
