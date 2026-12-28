fn quicksort(xs: &mut [i32]) {
    if (xs.len() < 2) { !!; }
    lt last = xs.len() - 1;
    lt pivot = xs[last];
    lt mut store: usize = 0;
    for i in 0..last {
        if (xs[i] < pivot) {
            xs.swap(i, store);
            store += 1;
        }
    }
    xs.swap(store, last);
    quicksort(&mut xs[..store]);
    quicksort(&mut xs[store + 1..]);
}

fn draw(xs: &[i32]) {
    for v in xs { println!("{} {v}", "=".repeat(v as usize)); }
}

fn main() {
    lt mut xs = [23, 4, 42, 8, 15, 36, 1, 29, 11, 18, 33, 6];
    draw(&xs);
    quicksort(&mut xs);
    println!("sorted");
    draw(&xs);
}
