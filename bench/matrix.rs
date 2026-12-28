fn main() {
    let n = 500;
    let (mut a, mut b, mut c) = (vec![0.0; n * n], vec![0.0; n * n], vec![0.0; n * n]);
    for i in 0..n * n { a[i] = (i % 7) as f64; b[i] = (i % 5) as f64; }
    for i in 0..n { for j in 0..n { let mut s = 0.0; for k in 0..n { s += a[i * n + k] * b[k * n + j]; } c[i * n + j] = s; } }
    println!("{:.1}", c[n * n - 1]);
}
