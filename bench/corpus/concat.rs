fn main() {
    let n = 20000;
    let mut s = String::new();
    for i in 0..n {
        s.push_str(&i.to_string());
        s.push(';');
    }
    let mut checksum: i64 = 0;
    for b in s.bytes() {
        checksum += b as i64;
    }
    println!("len={} checksum={}", s.len(), checksum);
}
