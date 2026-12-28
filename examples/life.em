lt const W = 20;
lt const H = 10;

fn neighbours(board: &[[]bool], x: i32, y: i32): i32 {
    lt mut count = 0;
    for dy in -1..=1 {
        for dx in -1..=1 {
            if (dx == 0 && dy == 0) { !; }
            if (board[(y + dy + H) % H][(x + dx + W) % W]) { count += 1; }
        }
    }
    !count;
}

fn main() {
    lt mut board = [H; [W; false]];
    for (x, y) in [(2, 1), (3, 2), (1, 3), (2, 3), (3, 3)] { board[y][x] = true; }

    for generation in 0..=8 {
        if (generation % 4 == 0) {
            println!("generation {generation}");
            for row in &board {
                for cell in row { print!("{}", if (cell) { !"O "; } else { !". "; }); }
                println!("");
            }
        }
        lt next = for y in 0..H {
            !for x in 0..W {
                lt n = neighbours(&board, x, y);
                !n == 3 || (n == 2 && board[y][x]);
            };
        };
        board = #next;
    }
}
