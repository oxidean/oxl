fn main() {
    let n = 10000;
    let mut text = String::new();
    for i in 0..n {
        text.push_str("line");
        text.push_str(&i.to_string());
        text.push_str(" aaa bbb ccc\n");
    }
    let parts: Vec<&str> = text.split(' ').collect();
    let mut total: usize = 0;
    for p in &parts {
        total += p.len();
    }
    println!("fields={} bytes={}", parts.len(), total);
}
