// Ends of life in every way a scope can end. Each Noisy prints when it dies.
struct Noisy { id: i32 }
bind Noisy { $ { print!("-{self.id} "); } }
struct Pair { a: Noisy, b: Noisy }
enum Slot { Full(Noisy), Empty }
fn make(id: i32): Noisy -> Noisy { id: id };
fn pick(first: bool): Noisy { lt a = make(1); lt b = make(2); if (first) { !!a; } !b; }
fn eat(n: #Noisy) { print!("eat "); }
fn fails(n: i32): Result<Noisy, string> { lt local = make(50); if (n == 0) { !!Result::Err("no"); } !Result::Ok(make(51)); }
fn chain(): Result<i32, string> { lt before = make(60); lt got = fails(0)?!!; !Result::Ok(got.id); }
fn end(s: &[char]) { println!("| {s}"); }
fn main() {
    { lt a = make(1); lt b = make(2); } end("reverse order");
    { lt a = pick(true); print!("got {a.id} "); } end("bail with a value");
    { lt a = pick(false); print!("got {a.id} "); } end("pass a value");
    { lt a = make(3); eat(#a); print!("after "); } end("moved into a call");
    { lt a = make(4); $a; print!("after "); } end("consumed early");
    { lt mut a = make(5); a = make(6); print!("replaced "); } end("assignment ends the old value");
    { lt a = make(7); lt n = 1; if (n == 1) { eat(#a); } print!("joined "); } end("moved on one path");
    { lt a = make(8); lt n = 2; if (n == 1) { eat(#a); } print!("joined "); } end("kept on the other path");
    { for i in 0..3 { lt a = make(i); if (i == 1) { !; } print!("body "); } } end("next round");
    { for i in 0..3 { lt a = make(i); if (i == 1) { %loop!!; } print!("body "); } } end("leave the loop");
    { lt p = Pair { a: make(9), b: make(10) }; lt Pair { a, b } = #p; print!("open "); } end("taken apart");
    { lt p = Pair { a: make(11), b: make(12) }; lt Pair { a: x, .. } = #p; print!("half "); } end("rest ends at once");
    { lt s = Slot::Full(make(13)); match (#s) { Slot::Full(n) -> { print!("in {n.id} "); }, Slot::Empty -> {} } print!("out "); } end("moved by match");
    { lt s = Slot::Full(make(14)); match (s) { Slot::Full(n) -> { print!("see {n.id} "); }, Slot::Empty -> {} } print!("out "); } end("seen by match");
    { lt mut xs: []Noisy = []; xs.append(make(15)); xs.append(make(16)); lt x = xs.pop(); lt y = xs.remove(0); print!("empty {xs.len()} "); } end("list");
    { lt xs = for i in 20..23 { !make(i); }; print!("{xs.len()} "); } end("collected");
    { lt h = Heap::new(make(24)); lt o: ?Heap<Noisy> = #h; print!("{o != nen} "); } end("boxed");
    { lt a = make(25); lt f = |[#a]| () -> a.id; print!("{f()} "); } end("captured");
    { $ { print!("first "); } $ { print!("second "); } lt a = make(26); } end("clean-up order");
    { lt t = chain(); print!("{t} "); } end("error passed on");
    { lt a = { lt inner = make(27); lt other = make(28); !inner; }; print!("block "); } end("out of a block");
    { { lt inner = make(29); !inner; } print!("hoisted {inner.id} "); } end("hoisted");
    { make(30); print!("dropped "); } end("never named");
    { lt mut m: Map<i32, Noisy> = Map::new(); m.set(1, make(31)); m.set(1, make(32)); lt k = 1; m.remove(&k); print!("removed "); } end("map");
    { lt $once = make(33); print!("{once.id} "); print!("later "); } end("read once");
    { lt t = (make(34), make(35)); lt (a, _) = #t; print!("kept {a.id} "); } end("tuple");
    { lt mut o: ?Noisy = make(36); if (o != nen) { lt inner = #o; print!("took {inner.id} "); } print!("done "); } end("moved out of a voidable");
    { lt mut xs = for i in 40..42 { !make(i); }; while let n = xs.pop() { print!("w{n.id} "); } } end("while let");
}
