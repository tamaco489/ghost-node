// sqlgen は、マスターの CSV から、DB に投入する SQL を生成する。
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
	if err := generateMaster(masterDir, generatedDir); err != nil {
		fmt.Fprintf(os.Stderr, "マスターの SQL を生成できない。何も書き出していない\n%v\n", err)
		os.Exit(1)
	}
}
