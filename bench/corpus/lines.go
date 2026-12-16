package main

import "fmt"
import "strconv"
import "strings"

func main() {
	n := 10000
	var b strings.Builder
	for i := 0; i < n; i++ {
		b.WriteString("line" + strconv.Itoa(i) + " aaa bbb ccc\n")
	}
	parts := strings.Split(b.String(), " ")
	total := 0
	for _, p := range parts {
		total += len(p)
	}
	fmt.Printf("fields=%d bytes=%d\n", len(parts), total)
}
