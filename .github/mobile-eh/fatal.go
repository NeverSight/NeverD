package main

import (
	"os"
	_ "unsafe"
)

//go:linkname runtimeThrow runtime.throw
func runtimeThrow(message string)

//go:noinline
func terminate(code int) int {
	if code == 0 {
		return 7
	}
	defer func() {
		if recover() == nil {
			panic("unexpected cleanup")
		}
		panic("unexpected recovery")
	}()
	runtimeThrow("terminal control")
	return 9
}

func main() {
	if len(os.Args) > 1 {
		terminate(1)
	}
	println(terminate(0))
}
