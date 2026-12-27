def main():
    limit = 20000000
    composite = []
    for i in range(limit):
        composite.append(False)
    count = 0
    for i in range(2, limit):
        if not composite[i]:
            count += 1
            j = i * i
            while j < limit:
                composite[j] = True
                j += i
    print(count)

main()
