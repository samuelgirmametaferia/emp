// A moved variable can be filled again, names can match the library's, and loops can have labels.
struct Noisy { id: i32 }
bind Noisy { $ { print!("-{self.id} "); } }
struct Entry { word: string, n: i32 }
struct Hash { size: i32 }
use { Map } from std::collections;
fn max(a: i32, b: i32): i32 -> a * 100 + b;
fn wrap(n: #Noisy): Noisy { lt id = n.id; !Noisy { id: id * 10 }; }
fn count(n: i32) { if (n == 0) { !!; } print!("{n} "); count(n - 1); }
fn main() {
    lt mut a = Noisy { id: 1 };
    a = wrap(#a);
    println!("| {a.id}");
    for i in 2..4 { a = wrap(#a); print!("{i} "); }
    println!("|");
    lt n = 3;
    lt mut b = Noisy { id: 7 };
    $b;
    if (n == 3) { b = Noisy { id: 8 }; }
    println!("| {max(1, 2)} {Hash { size: 4 }.size}");
    lt mut counts: Map<string, i32> = Map::new();
    counts.set("x", 1);
    lt mut words = [Entry { word: "b", n: 2 }, Entry { word: "a", n: 1 }];
    words.append(Entry { word: "c", n: 3 });
    println!("{words} {counts.len()} {[3, 1, 2].sum()}");
    lt w = words[0]; println!("{w is Entry { n: 2, .. }} {words.pop() is nen} {n is 4..9}");
    count(3);
    println!("{} {}", counts.get_or(&"x".to_list(), 0), counts.get_or(&"y".to_list(), -1));
    outer- for i in 0..4 {
        inner- while (true) {
            if (i == 1) { %outer!; }
            if (i == 3) { %outer!!; }
            %inner!!;
        }
        println!("round {i}");
    }
}
