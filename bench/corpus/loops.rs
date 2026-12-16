fn main() {
    let n: i64 = 2_000_000;
    let mut acc: i64 = 0;
    let mut facc: f64 = 0.0;
    let mut i: i64 = 0;
    while i < n {
        acc += i * 3 + 1;
        facc += (i as f64) * 0.5;
        i += 1;
    }
    println!("sum={} fsum={}", acc, facc as i64);
}
