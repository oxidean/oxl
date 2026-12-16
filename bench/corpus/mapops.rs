use std::collections::HashMap;

fn main() {
    let n: i64 = 200_000;
    let mut m: HashMap<String, i64> = HashMap::new();
    let mut i: i64 = 0;
    while i < n {
        m.insert(format!("k{}", i), i);
        i += 1;
    }
    let mut hits: i64 = 0;
    i = 0;
    while i < n {
        if let Some(&v) = m.get(&format!("k{}", i)) {
            if v == i {
                hits += 1;
            }
        }
        i += 1;
    }
    i = 0;
    while i < n / 2 {
        m.remove(&format!("k{}", i));
        i += 1;
    }
    println!("hits={} left={}", hits, m.len());
}
