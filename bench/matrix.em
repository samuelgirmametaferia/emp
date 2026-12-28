chaos fn cell(a: &[f64], b: &[f64], i: usize, j: usize, n: usize): f64 { lt mut s = 0.0; for k in 0..n { s = s + a[i * n + k] * b[k * n + j]; } !s; }
fn main() {
    lt n: usize = 500;
    lt mut a = [n * n; 0.0];
    lt mut b = [n * n; 0.0];
    lt mut c = [n * n; 0.0];
    for i in 0..n * n { a[i] = (i % 7) as f64; b[i] = (i % 5) as f64; }
    for i in 0..n { for j in 0..n { c[i * n + j] = cell(&a, &b, i, j, n); } }
    println!("{c[n * n - 1]}");
}
