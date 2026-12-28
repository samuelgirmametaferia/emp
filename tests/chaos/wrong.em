// Reordering these additions changes the answer, so the unchecked version must be caught and dropped.
chaos fn lost(big: f64, small: f64): f64 { !(small + big) - big; }
fn main() {
    lt mut t = 0.0;
    for i in 0..1000 { t = t + lost(10000000000000000.0, 1.0); }
    println!("{t}");
}
