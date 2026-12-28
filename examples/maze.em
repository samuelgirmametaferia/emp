lt const W = 61;
lt const H = 21;

enum Cell { Wall, Open, Path }

// A small random number generator. Change the seed for a new maze.
struct Random { state: u64 }
bind Random {
    fn below(self: &mut Self, n: usize): usize {
        self.state ^= self.state << 13;
        self.state ^= self.state >> 7;
        self.state ^= self.state << 17;
        !(self.state % n as u64) as usize;
    }
}

fn main() {
    lt mut random = Random { state: 2027 };
    lt mut maze = [H; [W; Cell::Wall]];
    lt steps = [(1, 0), (-1, 0), (0, 1), (0, -1)];

    // Carve two cells at a time and back up at dead ends.
    lt mut trail = [(1, 1)];
    maze[1][1] = Cell::Open;
    while let (x, y) = trail.pop() {
        lt choices = steps.filter(|[&maze, x, y]| (s: &(i32, i32)) -> {
            lt nx = x + s.0 * 2;
            lt ny = y + s.1 * 2;
            !nx > 0 && nx < W && ny > 0 && ny < H && maze[ny][nx] is Cell::Wall;
        });
        if (choices.is_empty()) { !; }
        lt (dx, dy) = choices[random.below(choices.len())];
        maze[y + dy][x + dx] = Cell::Open;
        maze[y + dy * 2][x + dx * 2] = Cell::Open;
        trail.append((x, y));
        trail.append((x + dx * 2, y + dy * 2));
    }

    // Breadth-first search from the bottom right to the top left.
    lt mut parent = [H; [W; (0, 0)]];
    lt mut queue = [(W - 2, H - 2)];
    parent[H - 2][W - 2] = (W - 2, H - 2);
    lt mut head: usize = 0;
    while (head < queue.len()) {
        lt (x, y) = queue[head];
        head += 1;
        for (dx, dy) in steps {
            lt nx = x + dx;
            lt ny = y + dy;
            if (maze[ny][nx] is Cell::Open && parent[ny][nx].0 == 0) {
                parent[ny][nx] = (x, y);
                queue.append((nx, ny));
            }
        }
    }

    lt mut at = (1, 1);
    lt mut count = 0;
    while (at.0 != W - 2 || at.1 != H - 2) {
        maze[at.1][at.0] = Cell::Path;
        at = parent[at.1][at.0];
        count += 1;
    }
    maze[at.1][at.0] = Cell::Path;

    for row in &maze {
        for cell in row { print!("{}", match (cell) { Cell::Wall -> "#", Cell::Open -> " ", Cell::Path -> "." }); }
        println!("");
    }
    println!("solved in {count} steps");
}
