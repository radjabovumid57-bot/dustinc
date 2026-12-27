def main():
    numbers = {}
    for i in range(1000000):
        numbers[i * 7] = i
    total = 0
    for i in range(3000000):
        total += numbers.get(i * 3, 1)
    print(len(numbers), total)

main()
