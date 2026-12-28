struct Resource { name: string }
bind Resource { $ { println!("end {self.name}"); } }

fn open(name: &[char]): Resource -> Resource { name: name.to_list() };
fn hand_over(r: #Resource) { println!("received {r.name}"); }

fn main() {
    lt first = open("first");
    lt second = open("second");
    {
        lt inner = open("inner");
        lt view = &second;                  // a reference to an outer value
        println!("using {view.name}");
        lt !kept = open("kept");            // passed out to the outer scope
    }                                       // inner ends here
    hand_over(#first);                      // first moves into the function
    $second;                                // second ends early
    println!("still here: {kept.name}");
}
