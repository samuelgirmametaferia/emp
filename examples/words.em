use { Map } from std::collections;

struct Entry { word: string, count: i32 }
bind Entry to Ord {
    fn lt(self: &Self, other: &Self): bool {
        if (self.count != other.count) { !!self.count > other.count; }
        !self.word < other.word;
    }
}

fn main() {
    lt text = "the cat saw the dog and the dog saw a bird";
    lt mut counts: Map<string, i32> = Map::new();
    for word in text.split(' ') {
        lt key = word.to_list();
        lt before = counts.get_or(&key, 0);
        counts.set(#key, before + 1);
    }
    lt mut entries = for word in counts.keys() { !Entry { word: word, count: counts.get_or(&word, 0) }; };
    entries.sort();
    for e in &entries { println!("{e.word}: {e.count}"); }
}
