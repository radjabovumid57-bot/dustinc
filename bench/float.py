def main():
    total = 0
    for y in range(400):
        for x in range(600):
            cr = x / 200.0 - 2.0
            ci = y / 200.0 - 1.0
            a = 0.0
            b = 0.0
            steps = 0
            while steps < 200 and a * a + b * b < 4.0:
                next = a * a - b * b + cr
                b = 2.0 * a * b + ci
                a = next
                steps += 1
            total += steps
    print(total)

main()
