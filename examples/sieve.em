fn main() {
    lt n = 5000000;
    lt start = clock_ms();
    lt mut prime = [n; true];
    lt mut count = 0;
    lt mut largest = 0;
    for i in 2..n {
        if (!prime[i]) { !; }
        count += 1;
        largest = i;
        lt mut m = i * 2;
        while (m < n) {
            prime[m] = false;
            m += i;
        }
    }
    println!("{count} primes, the largest is {largest}");
    println!("{(clock_ms() - start) as i32} ms");
}
