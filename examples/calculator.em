enum Expr {
    Num(f64),
    Op(char, Heap<Expr>, Heap<Expr>),
}

struct Parser { text: string, at: usize }
bind Parser {
    fn peek(self: &mut Self): char {
        while (self.at < self.text.len() && self.text[self.at] == ' ') { self.at += 1; }
        !if (self.at < self.text.len()) { !self.text[self.at]; } else { !'.'; };
    }
    fn number(self: &mut Self): Result<f64, string> {
        lt from = self.at;
        while (self.at < self.text.len() && self.text[self.at] >= '0' && self.text[self.at] <= '9') { self.at += 1; }
        if (from == self.at) { !!Result::Err(format!("expected a number at position {from}")); }
        !Result::Ok(self.text[from..self.at].parse_int().unwrap_or(0) as f64);
    }
    fn factor(self: &mut Self): Result<Expr, string> {
        if (self.peek() != '(') { !!Result::Ok(Expr::Num(self.number()?!!)); }
        self.at += 1;
        lt inner = self.sum()?!!;
        if (self.peek() != ')') { !!Result::Err("a parenthesis is not closed"); }
        self.at += 1;
        !Result::Ok(#inner);
    }
    fn product(self: &mut Self): Result<Expr, string> {
        lt mut left = self.factor()?!!;
        while (self.peek() == '*' || self.peek() == '/') {
            lt op = self.peek();
            self.at += 1;
            lt right = self.factor()?!!;
            left = Expr::Op(op, Heap::new(#left), Heap::new(#right));
        }
        !Result::Ok(#left);
    }
    fn sum(self: &mut Self): Result<Expr, string> {
        lt mut left = self.product()?!!;
        while (self.peek() == '+' || self.peek() == '-') {
            lt op = self.peek();
            self.at += 1;
            lt right = self.product()?!!;
            left = Expr::Op(op, Heap::new(#left), Heap::new(#right));
        }
        !Result::Ok(#left);
    }
}

fn value(e: &Expr): f64 {
    !match (e) {
        Expr::Num(n) -> n,
        Expr::Op(op, a, b) -> {
            lt x = value(a);
            lt y = value(b);
            !match (op) { '+' -> x + y, '-' -> x - y, '*' -> x * y, _ -> x / y };
        },
    };
}

fn main() {
    for line in ["2 + 3 * 4", "(1 + 2) * (3 + 4)", "10 / 4 - 1", "7 * (2 + "] {
        lt mut parser = Parser { text: line, at: 0 };
        match (parser.sum()) {
            Result::Ok(e) -> { println!("{line} = {value(&e)}"); },
            Result::Err(m) -> { println!("{line}: {m}"); },
        }
    }
}
