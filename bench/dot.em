chaos fn dot(a: &[f64], b: &[f64], n: usize): f64 { lt mut s = 0.0; for i in 0..n { s = s + a[i] * b[i]; } !s; }
fn main() {
    lt n: usize = 100000;
    lt mut a = [n; 1.5];
    lt b = [n; 2.0];
    lt mut t = 0.0;
    for r in 0..3000 { a[r] = 2.0; t = t + dot(&a, &b, n); }
    println!("{t}");
}
