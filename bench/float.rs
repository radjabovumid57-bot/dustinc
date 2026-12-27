fn main() {
    let mut total = 0i64;
    for y in 0..400 {
        for x in 0..600 {
            let cr = x as f64 / 200.0 - 2.0;
            let ci = y as f64 / 200.0 - 1.0;
            let (mut a, mut b, mut steps) = (0.0f64, 0.0f64, 0);
            while steps < 200 && a * a + b * b < 4.0 {
                let next = a * a - b * b + cr;
                b = 2.0 * a * b + ci;
                a = next;
                steps += 1;
            }
            total += steps;
        }
    }
    println!("{}", total);
}
