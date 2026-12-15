package main

import "fmt"

func ponger(ca chan int64, cb chan int64, n int64) {
	for i := int64(0); i < n; i++ {
		v := <-ca
		cb <- v + 1
	}
}

func main() {
	n := int64(20000)
	ca := make(chan int64)
	cb := make(chan int64)
	var sum int64
	go ponger(ca, cb, n)
	for i := int64(0); i < n; i++ {
		ca <- i
		sum += <-cb
	}
	fmt.Printf("bounces=%d sum=%d\n", n, sum)
}
