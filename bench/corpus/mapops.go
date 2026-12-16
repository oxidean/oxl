package main

import "fmt"
import "strconv"

func main() {
	n := 200000
	m := make(map[string]int64)
	for i := int64(0); i < int64(n); i++ {
		m["k"+strconv.FormatInt(i, 10)] = i
	}
	hits := 0
	for i := int64(0); i < int64(n); i++ {
		if v, ok := m["k"+strconv.FormatInt(i, 10)]; ok && v == i {
			hits++
		}
	}
	for i := int64(0); i < int64(n/2); i++ {
		delete(m, "k"+strconv.FormatInt(i, 10))
	}
	fmt.Printf("hits=%d left=%d\n", hits, len(m))
}
