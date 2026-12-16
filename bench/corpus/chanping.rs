use std::sync::mpsc;

fn main() {
    let n: i64 = 20000;
    let (ta, ra) = mpsc::channel::<i64>();
    let (tb, rb) = mpsc::channel::<i64>();
    std::thread::spawn(move || {
        for _ in 0..n {
            let v = ra.recv().unwrap();
            tb.send(v + 1).unwrap();
        }
    });
    let mut sum: i64 = 0;
    for i in 0..n {
        ta.send(i).unwrap();
        sum += rb.recv().unwrap();
    }
    println!("bounces={} sum={}", n, sum);
}
