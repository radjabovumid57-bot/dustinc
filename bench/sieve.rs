fn main() {
    let limit: usize = 20_000_000;
    let mut composite: Vec<bool> = Vec::new();
    for _ in 0..limit { composite.push(false); }
    let mut count = 0i64;
    for i in 2..limit {
        if !composite[i] {
            count += 1;
            let mut j = i * i;
            while j < limit {
                composite[j] = true;
                j += i;
            }
        }
    }
    println!("{}", count);
}
