fn main() {
    let n = 500_000i64;
    let mut v: Vec<i64> = Vec::new();
    let mut i = 0i64;
    while i < n {
        v.push(i * 7);
        i += 1;
    }
    let mut sum: i64 = 0;
    for x in &v {
        sum += x;
    }
    println!("n={} sum={}", v.len(), sum);
}
