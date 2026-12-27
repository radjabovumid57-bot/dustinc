def main():
    total = 0
    for round in range(5):
        words = []
        for i in range(200000):
            words.append("item " + str(i + round))
        for w in words:
            total += len(w)
    print(total)

main()
