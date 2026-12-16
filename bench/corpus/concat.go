package main

import "fmt"
import "strconv"

func main() {
	n := 20000
	s := ""
	for i := 0; i < n; i++ {
		s += strconv.Itoa(i) + ";"
	}
	checksum := int64(0)
	for i := 0; i < len(s); i++ {
		checksum += int64(s[i])
	}
	fmt.Printf("len=%d checksum=%d\n", len(s), checksum)
}
