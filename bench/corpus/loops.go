package main

import "fmt"

func main() {
	n := int64(2000000)
	var acc int64
	facc := float64(0)
	for i := int64(0); i < n; i++ {
		acc += i*3 + 1
		facc += float64(i) * 0.5
	}
	fmt.Printf("sum=%d fsum=%d\n", acc, int64(facc))
}
