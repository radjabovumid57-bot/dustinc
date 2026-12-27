use std::collections::HashMap;
fn main() {
    let mut numbers: HashMap<i64, i64> = HashMap::new();
    for i in 0..1_000_000i64 { numbers.insert(i * 7, i); }
    let mut total = 0i64;
    for i in 0..3_000_000i64 { total += *numbers.get(&(i * 3)).unwrap_or(&1); }
    println!("{} {}", numbers.len(), total);
}
