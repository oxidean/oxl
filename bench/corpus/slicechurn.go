package main

import "fmt"

func main() {
	n := 500000
	v := make([]int64, 0)
	for i := 0; i < n; i++ {
		v = append(v, int64(i*7))
	}
	var sum int64
	for i := 0; i < len(v); i++ {
		sum += v[i]
	}
	fmt.Printf("n=%d sum=%d\n", len(v), sum)
}
