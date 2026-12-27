fn count(first: i64, last: i64) -> i64 {
    let mut found = 0;
    let mut n = first;
    while n < last {
        let mut prime = n > 1;
        let mut d = 2;
        while d * d <= n {
            if n % d == 0 { prime = false; break; }
            d += 1;
        }
        if prime { found += 1; }
        n += 4;
    }
    found
}
fn main() {
    let tasks: Vec<_> = (0..4).map(|i| std::thread::spawn(move || count(i, 3_000_000))).collect();
    let total: i64 = tasks.into_iter().map(|t| t.join().unwrap()).sum();
    println!("{}", total);
}
