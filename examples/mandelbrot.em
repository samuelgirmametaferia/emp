// How many steps the point (cx, cy) takes to escape.
fn escape(cx: f64, cy: f64): i32 {
    lt mut x = 0.0;
    lt mut y = 0.0;
    for n in 0..200 {
        if (x * x + y * y > 4.0) { %fn!!n; }
        lt next = x * x - y * y + cx;
        y = 2.0 * x * y + cy;
        x = next;
    }
    !200;
}

fn main() {
    lt shades = " .:-=+*#%@";
    for row in 0..28 {
        lt line = for col in 0..78 {
            lt n = escape(col as f64 / 32.0 - 2.0, row as f64 / 11.5 - 1.18);
            !shades[min(n / 2, 9)];
        };
        println!("{line}");
    }
}
