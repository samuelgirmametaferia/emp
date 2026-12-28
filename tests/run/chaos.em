// Chaos functions give the same answers as checked ones, and a bad index still stops the program.
chaos fn total(xs: &[i32], n: usize): i32 { lt mut s = 0; for i in 0..n { s = s + xs[i]; } !s; }
chaos fn half(a: i32, b: i32): i32 { !a / b; }
chaos fn mean(xs: &[f64]): f64 { lt mut s = 0.0; for x in xs { s = s + x; } !s / xs.len() as f64; }
chaos fn fib(n: i32): i64 { if (n < 2) { !!n as i64; } !fib(n - 1) + fib(n - 2); }
fn main() {
    lt xs = [1, 2, 3];
    lt ys = [1.0, 2.0, 6.0];
    lt mut t = 0.0;
    for i in 0..1000 { t = t + mean(&ys); }
    println!("{total(&xs, 3)} {half(9, 3)} {t} {fib(20)}");
    println!("{total(&xs, 4000000000)}");
}
