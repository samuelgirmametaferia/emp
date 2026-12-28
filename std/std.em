// The part of EMP that is written in EMP. It is compiled into every program that uses it.

extern "C" {
    fn emp_math(which: i32, a: f64, b: f64): f64;
    fn emp_clock(): f64;
    fn emp_read_line(): ?string;
    fn emp_parse_float(s: &[char], out: &mut f64): bool;
}

// ---- values that may be missing or wrong ------------------------------------------------
pub enum Result<T, E> { Ok(T), Err(E) }

bind<T, E> Result<T, E> {
    fn is_ok(self: &Self): bool -> match (*self) { Result::Ok(_) -> true, Result::Err(_) -> false };
    fn is_err(self: &Self): bool -> !self.is_ok();
    fn unwrap_or(self: #Self, other: #T): T {
        !match (#self) { Result::Ok(v) -> #v, Result::Err(_) -> #other };
    }
    fn unwrap(self: #Self): T {
        !match (#self) { Result::Ok(v) -> #v, Result::Err(e) -> panic!("unwrap found an error: {e}") };
    }
    fn map_err<F, G: fn(E): F>(self: #Self, change: G): Result<T, F> {
        !match (#self) { Result::Ok(v) -> Result::Ok(#v), Result::Err(e) -> Result::Err(change(#e)) };
    }
}
bind<T> ?T {
    fn unwrap_or(self: #Self, other: #T): T {
        !match (#self) { nen -> #other, v -> #v };
    }
    fn unwrap(self: #Self): T {
        !match (#self) { nen -> panic!("unwrap found nen"), v -> #v };
    }
    fn ok_or<E>(self: #Self, error: #E): Result<T, E> {
        !match (#self) { nen -> Result::Err(#error), v -> Result::Ok(#v) };
    }
}

// ---- contracts --------------------------------------------------------------------------
pub contract Iterator { type Item; fn next(self: &mut Self): ?Self::Item; }
pub contract Display { fn show(self: &Self): string; }
pub contract Add { fn add(self: &Self, other: &Self): Self; }
pub contract Sub { fn sub(self: &Self, other: &Self): Self; }
pub contract Mul { fn mul(self: &Self, other: &Self): Self; }
pub contract Div { fn div(self: &Self, other: &Self): Self; }
pub contract Rem { fn rem(self: &Self, other: &Self): Self; }
pub contract Ord { fn lt(self: &Self, other: &Self): bool; }

// ---- numbers ----------------------------------------------------------------------------
bind f64 {
    fn sqrt(self: Self): f64 -> emp_math(0, self, 0.0);
    fn floor(self: Self): f64 -> emp_math(1, self, 0.0);
    fn ceil(self: Self): f64 -> emp_math(2, self, 0.0);
    fn round(self: Self): f64 -> emp_math(3, self, 0.0);
    fn sin(self: Self): f64 -> emp_math(4, self, 0.0);
    fn cos(self: Self): f64 -> emp_math(5, self, 0.0);
    fn exp(self: Self): f64 -> emp_math(6, self, 0.0);
    fn ln(self: Self): f64 -> emp_math(7, self, 0.0);
    fn pow(self: Self, by: f64): f64 -> emp_math(8, self, by);
    fn atan2(self: Self, x: f64): f64 -> emp_math(9, self, x);
    fn abs(self: Self): f64 -> if (self < 0.0) { !(-self); } else { !self; };
}
pub fn min<T: Copy>(a: T, b: T): T -> if (a < b) { !a; } else { !b; };
pub fn max<T: Copy>(a: T, b: T): T -> if (a > b) { !a; } else { !b; };
pub fn abs<T: Number>(a: T): T { lt zero = a - a; if (a < zero) { !!(zero - a); } !a; }

// ---- views, and through them lists and arrays ---------------------------------------------
bind<T> &[T] {
    fn first(self: Self): ?&T -> if (self.len() > 0) { !&self[0]; } else { !nen; };
    fn last(self: Self): ?&T -> if (self.len() > 0) { !&self[self.len() - 1]; } else { !nen; };
    fn get(self: Self, i: usize): ?&T -> if (i < self.len()) { !&self[i]; } else { !nen; };
    fn index_of(self: Self, what: &T): ?usize {
        for i in 0..self.len() { if (self[i] == *what) { %fn!!i; } }
        !nen;
    }
    fn contains(self: Self, what: &T): bool {
        for i in 0..self.len() { if (self[i] == *what) { %fn!!true; } }
        !false;
    }
    fn to_list(self: Self): []T { lt mut out: []T = []; for x in self { out.append(x.clone()); } !out; }
    fn map<U, F: fn(&T): U>(self: Self, f: F): []U {
        lt mut out: []U = [];
        for i in 0..self.len() { out.append(f(&self[i])); }
        !out;
    }
    fn filter<F: fn(&T): bool>(self: Self, keep: F): []T {
        lt mut out: []T = [];
        for i in 0..self.len() { if (keep(&self[i])) { out.append(self[i].clone()); } }
        !out;
    }
    fn fold<A, F: fn(A, &T): A>(self: Self, start: #A, f: F): A {
        lt mut total = #start;
        for i in 0..self.len() { total = f(total, &self[i]); }
        !total;
    }
    fn sum(self: Self): T {
        lt mut total: T;
        for i in 0..self.len() { total = total + self[i]; }
        !total;
    }
}
bind<T> &mut [T] {
    fn reverse(self: Self) {
        lt n = self.len();
        for i in 0..n / 2 { self.swap(i, n - 1 - i); }
    }
    // Heap sort: in place, and never slow.
    fn sort(self: Self) {
        lt n = self.len();
        lt mut start = n / 2;
        while (start > 0) { start -= 1; sift(self, start, n); }
        lt mut end = n;
        while (end > 1) { end -= 1; self.swap(0, end); sift(self, 0, end); }
    }
    fn fill(self: Self, value: T) { for i in 0..self.len() { self[i] = value.clone(); } }
}
fn sift<T>(xs: &mut [T], from: usize, end: usize) {
    lt mut root = from;
    loop {
        lt mut child = root * 2 + 1;
        if (child >= end) { %loop!!; }
        if (child + 1 < end && xs[child] < xs[child + 1]) { child += 1; }
        if (!(xs[root] < xs[child])) { %loop!!; }
        xs.swap(root, child);
        root = child;
    }
}

// ---- text -------------------------------------------------------------------------------
bind char {
    fn is_digit(self: Self): bool -> self >= '0' && self <= '9';
    fn is_alpha(self: Self): bool -> (self >= 'a' && self <= 'z') || (self >= 'A' && self <= 'Z');
    fn is_space(self: Self): bool -> self == ' ' || self == '\n' || self == '\t' || self == '\r';
    fn is_upper(self: Self): bool -> self >= 'A' && self <= 'Z';
    fn to_lower(self: Self): char -> if (self.is_upper()) { !((self as i32 + 32) as char); } else { !self; };
    fn to_upper(self: Self): char -> if (self >= 'a' && self <= 'z') { !((self as i32 - 32) as char); } else { !self; };
}
bind &[char] {
    fn starts_with(self: Self, what: &[char]): bool -> self.len() >= what.len() && &self[0..what.len()] == what;
    fn ends_with(self: Self, what: &[char]): bool -> self.len() >= what.len() && &self[self.len() - what.len()..] == what;
    fn find(self: Self, what: &[char]): ?usize {
        if (what.len() > self.len()) { !!nen; }
        for i in 0..=self.len() - what.len() { if (&self[i..i + what.len()] == what) { %fn!!i; } }
        !nen;
    }
    fn trim(self: Self): &[char] {
        lt mut a: usize = 0;
        lt mut b = self.len();
        while (a < b && self[a].is_space()) { a += 1; }
        while (b > a && self[b - 1].is_space()) { b -= 1; }
        !&self[a..b];
    }
    fn split(self: Self, by: char): []&[char] from self {
        lt mut parts: []&[char] = [];
        lt mut start: usize = 0;
        for i in 0..self.len() {
            if (self[i] == by) { parts.append(&self[start..i]); start = i + 1; }
        }
        parts.append(&self[start..]);
        !parts;
    }
    fn to_string(self: Self): string { lt mut out = ""; out.append(self); !out; }
    fn to_upper(self: Self): string { lt mut out = ""; for c in self { out.append(c.to_upper()); } !out; }
    fn to_lower(self: Self): string { lt mut out = ""; for c in self { out.append(c.to_lower()); } !out; }
    fn repeat(self: Self, n: usize): string { lt mut out = ""; for _ in 0..n { out.append(self); } !out; }
    fn parse_int(self: Self): ?i64 {
        lt negative = self.len() > 0 && self[0] == '-';
        lt mut i: usize = if (negative) { !1; } else { !0; };
        if (i >= self.len()) { !!nen; }
        lt mut n: i64 = 0;
        while (i < self.len()) defer (i += 1) {
            if (!self[i].is_digit() || n > 922337203685477579) { %fn!!nen; }
            n = n * 10 + (self[i] as i64 - 48);
        }
        !if (negative) { !(-n); } else { !n; };
    }
    fn parse_float(self: Self): ?f64 { lt mut x = 0.0; if (emp_parse_float(self, &mut x)) { !!x; } !nen; }
}

// ---- the outside world ------------------------------------------------------------------
pub fn read_line(): ?string -> emp_read_line();
pub fn clock_ms(): f64 -> emp_clock();

// ---- hash map ---------------------------------------------------------------------------
pub contract Hash { fn hash(self: &Self): u64; }
bind i32 to Hash { fn hash(self: &Self): u64 -> mix(*self as u64); }
bind i64 to Hash { fn hash(self: &Self): u64 -> mix(*self as u64); }
bind u64 to Hash { fn hash(self: &Self): u64 -> mix(*self); }
bind char to Hash { fn hash(self: &Self): u64 -> mix(*self as u64); }
bind string to Hash {
    fn hash(self: &Self): u64 {
        lt mut h: u64 = 14695981039346656037;
        for c in self { h = (h ^ c as u64) * 1099511628211; }
        !mix(h);
    }
}
fn mix(n: u64): u64 {
    lt mut x = n;
    x = (x ^ (x >> 30)) * 13787848793156543929;
    x = (x ^ (x >> 27)) * 10723151780598845931;
    !(x ^ (x >> 31));
}

// Entries stay in the order they were added; `slots` finds them by hash.
struct Entry<K, V> { key: K, value: V, hash: u64 }
pub struct Map<K, V> { entries: []Entry<K, V>, slots: []u32 }
bind<K: Hash, V> Map<K, V> {
    pub fn new(): Map<K, V> -> Map { entries: [], slots: [] };
    pub fn len(self: &Self): usize -> self.entries.len();
    fn slot(self: &Self, key: &K, hash: u64): usize {
        lt mask = self.slots.len() - 1;
        lt mut at = hash & mask;
        loop {
            lt n = self.slots[at];
            if (n == 0) { %fn!!at; }
            if (self.entries[n - 1].hash == hash && self.entries[n - 1].key == *key) { %fn!!at; }
            at = (at + 1) & mask;
        }
    }
    fn find(self: &Self, key: &K): ?usize {
        if (self.slots.len() == 0) { !!nen; }
        lt n = self.slots[self.slot(key, key.hash())];
        if (n == 0) { !!nen; }
        !(n as usize - 1);
    }
    fn rebuild(self: &mut Self, size: usize) {
        self.slots = [size; 0];
        lt mask = size - 1;
        for i in 0..self.entries.len() {
            lt mut at = self.entries[i].hash & mask;
            while (self.slots[at] != 0) { at = (at + 1) & mask; }
            self.slots[at] = (i + 1) as u32;
        }
    }
    pub fn set(self: &mut Self, key: #K, value: #V) {
        if ((self.entries.len() + 1) * 2 > self.slots.len()) { self.rebuild(max(8, self.slots.len() * 2)); }
        lt hash = key.hash();
        lt at = self.slot(&key, hash);
        lt n = self.slots[at];
        if (n != 0) { self.entries[n - 1].value = #value; !!; }
        self.entries.append(Entry { key: #key, value: #value, hash: hash });
        self.slots[at] = self.entries.len() as u32;
    }
    pub fn get(self: &Self, key: &K): ?&V from self {
        lt i = self.find(key);
        if (i == nen) { !!nen; }
        !&self.entries[i].value;
    }
    // A copy of the value, or `other` when the key is missing.
    pub fn get_or(self: &Self, key: &K, other: V): V {
        lt i = self.find(key);
        if (i == nen) { !!other; }
        !self.entries[i].value.clone();
    }
    pub fn has(self: &Self, key: &K): bool -> self.find(key) != nen;
    pub fn remove(self: &mut Self, key: &K): bool {
        lt i = self.find(key);
        if (i == nen) { !!false; }
        lt gone = self.entries.remove(i);
        self.rebuild(self.slots.len());
        !true;
    }
    pub fn keys(self: &Self): []K { lt mut out: []K = []; for i in 0..self.entries.len() { out.append(self.entries[i].key.clone()); } !out; }
}
