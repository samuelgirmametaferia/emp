struct Point { x: f64, y: f64 }
bind Point {
    fn length(self: &Self): f64 -> (self.x * self.x + self.y * self.y).sqrt();
}

enum Shape { Circle(i32), Rect(i32, i32) }

fn area(s: &Shape): i32 {
    !match (s) {
        Shape::Circle(r) -> 3 * r * r,
        Shape::Rect(w, h) -> w * h,
    };
}

fn primes(limit: i32): []i32 {
    lt mut found: []i32 = [];
    next- for n in 2..limit {
        for p in &found { if (n % p == 0) { %next!; } }
        found.append(n);
    }
    !found;
}

fn main() {
    $ { println!("done"); }                 // runs last

    lt p = Point { x: 3.0, y: 4.0 };
    println!("{p} has length {p.length()}");

    for s in [Shape::Rect(6, 7), Shape::Circle(2)] { println!("{s} area {area(&s)}"); }

    println!("{primes(40)}");

    lt grade = {
        lt score = 87;
        if (score >= 90) { !!"A"; }
        if (score >= 80) { !!"B"; }
        !"C";
    };
    println!("grade {grade}");
}
