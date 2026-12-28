// exercises markers, loops, guards and aliases
fn grade(n: i32): &[char] -> match (n) { 90..=100 -> "A", 80..90 -> "B", _ -> "C" };
fn find(xs: &[]i32, want: i32): ?usize {
    for (i, x) in xs.enumerate() { if (x == want) { %fn!!i; } }
    !nen;
}
fn early(n: i32): string {
    $ { println!("clean {n}"); }
    if (n > 1) { !!"big"; }
    !"small";
}
contract Shape { fn area(self: &Self): f64; fn describe(self: &Self): string -> format!("area {self.area()}"); }
struct Square { side: f64 }
bind Square to Shape { fn area(self: &Self): f64 -> self.side * self.side; }
bind Square to Display { fn show(self: &Self): string -> format!("[{self.side}]"); }
fn total<T: Shape>(xs: &[T]): f64 { lt mut t = 0.0; for x in xs { t += x.area(); } !t; }
struct Counter { at: u32, end: u32 }
bind Counter to Iterator { type Item = u32; fn next(self: &mut Self): ?u32 { if (self.at >= self.end) { !!nen; } self.at += 1; !(self.at - 1); } }
struct Stack<T> { items: []T }
bind<T> Stack<T> {
    fn new(): Stack<T> -> Stack { items: [] };
    fn push(self: &mut Self, x: #T) { self.items.append(#x); }
    fn pop(self: &mut Self): ?T -> self.items.pop();
}
enum Expr { Num(i64), Add(Heap<Expr>, Heap<Expr>), Mul(Heap<Expr>, Heap<Expr>) }
fn eval(e: &Expr): i64 -> match (*e) { Expr::Num(n) -> n, Expr::Add(a, b) -> eval(a) + eval(b), Expr::Mul(a, b) -> eval(a) * eval(b) };
fn apply(f: fn(i32): i32, x: i32): i32 -> f(x);
fn double(x: i32): i32 -> x * 2;
const LIMIT = 5;
fn main() {
    println!("{grade(95)} {grade(85)} {grade(3)}");
    lt xs = [4, 8, 15];
    println!("{find(&xs, 15)} {find(&xs, 1)}");
    println!("{early(1)} {early(5)}");
    lt sq = [Square { side: 2.0 }, Square { side: 3.0 }];
    println!("{total(&sq)} {sq[0].describe()} {sq}");
    for n in (Counter { at: 0, end: 3 }) { print!("{n} "); }
    println!("");
    lt mut st: Stack<string> = Stack::new();
    st.push("a"); st.push("b");
    while let s = st.pop() { println!("popped {s}"); }
    lt e = Expr::Add(Heap::new(Expr::Num(2)), Heap::new(Expr::Mul(Heap::new(Expr::Num(3)), Heap::new(Expr::Num(4)))));
    println!("{eval(&e)} {e}");
    println!("{apply(double, 21)}");
    lt mut a = 1;
    lt p = &mut@ a; lt q = &mut@ a;
    *p = 5; *q += 1;
    println!("{a} {*p}");
    lt first = outer- { for i in 0..10 { for j in 0..10 { if (i * j == 42) { %outer!!(i, j); } } } !(0, 0); };
    println!("{first}");
    lt mut n = 27; lt mut steps = 0;
    while (n != 1) defer (steps += 1) { if (n % 2 == 0) { n /= 2; !; } n = n * 3 + 1; }
    println!("{steps} {LIMIT}");
    lt (x, y) = (1, "two"); println!("{x} {y}");
    lt fixed = ~[1, 2, 3]; println!("{fixed} {fixed.len()} {fixed.map(|| (v: &i32) -> *v + 1)}");
    { lt inner = "hoisted"; !inner; }
    println!("{inner}");
    lt mut grid = [3; [3; 0]]; grid[1][2] = 7; println!("{grid}");
    lt mut words = ["pear", "fig", "apple"]; words.sort(); lt same = words[0] == "apple"; println!("{words} {same}");
    lt mut o: ?string = "x"; if (o != nen) { o.append("y"); println!("{o}"); } o = nen; println!("{o == nen}");
    if let v = words.pop() { println!("{v}"); } else { println!("none"); }
    lt z: u8 = 250; println!("{z + 10} {(300 as i64 as u8)} {-7 / 2} {-7 % 3} {1.0 / 3.0} {1e21} {0.1 + 0.2}");
    lt text = "x,y,,z"; for part in text.split(',') { print!("<{part}>"); } println!("");
    println!("{text + text}");
}
