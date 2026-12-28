#[inline(never)]
fn dot(a: &[f64], b: &[f64]) -> f64 { let mut s = 0.0; for i in 0..a.len() { s += a[i] * b[i]; } s }
fn main() {
    let n = 100000;
    let mut a = vec![1.5; n];
    let b = vec![2.0; n];
    let mut t = 0.0;
    for r in 0..3000 { a[r] = 2.0; t += dot(&a, &b); }
    println!("{:.1}", t);
}
