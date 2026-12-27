struct Particle { x: f64, y: f64, dx: f64, dy: f64 }
fn main() {
    let mut all: Vec<Particle> = Vec::new();
    for i in 0..100000 {
        all.push(Particle { x: (i % 100) as f64, y: (i % 37) as f64, dx: 1.5, dy: -0.5 });
    }
    for _ in 0..100 {
        for p in &mut all {
            p.x += p.dx;
            p.y += p.dy;
            if p.x > 100.0 || p.x < 0.0 { p.dx = -p.dx; }
            if p.y > 100.0 || p.y < 0.0 { p.dy = -p.dy; }
        }
    }
    let mut sum = 0.0;
    for p in &all { sum += p.x + p.y; }
    println!("{}", sum as i64);
}
