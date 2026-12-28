struct Point { x: f64, y: f64 }
enum Shape { Circle(f64), Rect { w: f64, h: f64 }, Empty }
bind Point to Add { fn add(self: &Self, o: &Self): Self -> Point { x: self.x + o.x, y: self.y + o.y }; }
bind Shape {
    fn area(self: &Self): f64 {
        !match (*self) {
            Shape::Circle(r) -> 3.14159 * r * r,
            Shape::Rect { w, h } -> w * h,
            Shape::Empty -> 0.0,
        };
    }
}
fn fib(n: i32): i32 { if (n < 2) { !!n; } !fib(n - 1) + fib(n - 2); }
fn divide(a: i32, b: i32): Result<i32, string> {
    if (b == 0) { !!Result::Err("division by zero"); }
    !Result::Ok(a / b);
}
fn twice(a: i32, b: i32): Result<i32, string> { lt x = divide(a, b)?!!; !Result::Ok(x * 2); }
struct Node { val: i32, next: ?Heap<Node> }
struct Loud { id: i32 }
bind Loud { $ { println!("drop {self.id}"); } }
fn main() {
    println!("{fib(20)}");
    lt p = Point { x: 1.0, y: 2.5 } + Point { x: 3.0, y: 4.0 };
    println!("{p}");
    lt shapes = [Shape::Circle(2.0), Shape::Rect { w: 2.0, h: 3.0 }, Shape::Empty];
    for s in &shapes { println!("{s} {s.area()}"); }
    println!("{twice(10, 2)} {twice(1, 0)}");
    lt mut xs = [5, 3, 9, 1];
    xs.append(7);
    xs.sort();
    println!("{xs} sum {xs.sum()} {xs.len()} {xs.contains(&9)}");
    lt sq = xs.map(|| (x: &i32) -> *x * *x);
    println!("{sq}");
    lt evens = for i in 0..10 { if (i % 2 == 0) { !i; } };
    println!("{evens}");
    lt node = Heap::new(Node { val: 1, next: Heap::new(Node { val: 2, next: nen }) });
    println!("{node}");
    lt words = "the quick brown fox".split(' ');
    println!("{words}");
    lt mut m: Map<string, i32> = Map::new();
    for w in "a b a c b a".split(' ') { lt k = w.to_string(); lt n = m.get(&k); lt c = if (n != nen) { !(*n + 1); } else { !1; }; $n; m.set(#k, c); }
    lt ka = "a"; println!("{m.keys()} {m.get(&ka)}");
    { lt a = Loud { id: 1 }; lt b = Loud { id: 2 }; lt c = #a; println!("moved"); }
    $defer println!("bye");
    lt q = "-42"; lt w = "3.25"; lt h = "  hi "; println!("{q.parse_int()} {w.parse_float()} {h.trim()}|");
}
