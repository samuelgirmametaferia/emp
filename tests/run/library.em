use { Map } from std::collections;

struct Item { name: string, price: f64 }
bind Item to Ord { fn lt(self: &Self, other: &Self): bool -> self.price < other.price; }
bind Item to Hash { fn hash(self: &Self): u64 -> self.name.hash(); }

fn parse(text: &[char]): Result<i64, string> -> text.parse_int().ok_or(format!("not a number: {text}"));
fn add(a: &[char], b: &[char]): Result<i64, string> { !Result::Ok(parse(a)?!! + parse(b)?!!); }

fn main() {
    lt xs = [3, 1, 2];
    println!("{xs.first()} {xs.last()} {xs.get(9)} {xs.index_of(&2)} {xs[1..].to_list()} {xs[..2].len()}");
    println!("{xs.filter(|| (x: &i32) -> *x > 1)} {xs.fold(10, || (a: i32, x: &i32) -> a + *x)}");
    lt mut ys = [1, 2, 3, 4, 5]; ys.reverse(); ys.swap(0, 4); println!("{ys}");
    ys.insert(1, 9); lt gone = ys.remove(0); println!("{ys} {gone} {ys.pop()}"); ys.fill(0); println!("{ys}"); ys.clear(); println!("{ys.is_empty()} {ys.pop()}");
    lt mut items = [Item { name: "b", price: 2.5 }, Item { name: "a", price: 1.0 }]; items.sort(); println!("{items}");
    lt mut prices: Map<Item, i32> = Map::new();
    prices.set(Item { name: "k", price: 0.0 }, 1);
    lt k = Item { name: "k", price: 0.0 }; println!("{prices.has(&k)} {prices.remove(&k)} {prices.has(&k)} {prices.len()}");
    println!("{} {} {} {} {}", add("1", "2"), add("1", "x"), add("4", "5").unwrap(), add("", "5").unwrap_or(-1), add("", "1").is_err());
    lt e = add("q", "1").map_err(|| (m: string) -> m.len()); println!("{e}");
    lt s = "Hello"; println!("{s.to_upper()} {s.to_lower()} {s.repeat(2)} {} {} {} {s.contains(&'e')} {s[0]} {&s[1..3]}", s.find("ll"), s.starts_with("He"), s.ends_with("lo"));
    lt mut t = s; t += " there"; t.append('!'); println!("{t} {s} {t > s} {} {s != t}", s < "Help");
    println!("{(2.0).sqrt()} {(2.0).pow(10.0)} {(-1.5).abs()} {(2.5).round()} {min(3, 2)} {max(1.5, 2.5)} {abs(-4)}");
    println!("{3.9 as i32} {-1 as i64 as u8} {'a' as i32 + 1} {98 as char} {7 as f64 / 2.0} {1 << 4 | 3} {~5} {6 ^ 3 & 1}");
    lt quoted = ["a\"b\n"]; println!("{i64_edge()} {u64_edge()} {quoted}");
    lt o: ?i32 = nen; println!("{o.unwrap_or(3)}");
}
fn i64_edge(): i64 { lt a: i64 = -9223372036854775808; !a; }
fn u64_edge(): u64 { lt a: u64 = 18446744073709551615; !a; }
