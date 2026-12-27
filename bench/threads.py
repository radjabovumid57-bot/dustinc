import sys
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor

def count(first, last=3000000):
    found = 0
    n = first
    while n < last:
        prime = n > 1
        d = 2
        while d * d <= n:
            if n % d == 0:
                prime = False
                break
            d += 1
        if prime:
            found += 1
        n += 4
    return found

if __name__ == "__main__":
    pool = ProcessPoolExecutor if "processes" in sys.argv else ThreadPoolExecutor
    with pool(4) as workers:
        print(sum(workers.map(count, range(4))))
