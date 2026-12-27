fn main() {
    let mut total = 0usize;
    for round in 0..5 {
        let mut words: Vec<String> = Vec::new();
        for i in 0..200000 { words.push("item ".to_string() + &(i + round).to_string()); }
        for w in &words { total += w.len(); }
    }
    println!("{}", total);
}
