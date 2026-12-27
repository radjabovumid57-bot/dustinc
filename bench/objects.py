class Particle:
    __slots__ = ("x", "y", "dx", "dy")

    def __init__(self, x, y, dx, dy):
        self.x, self.y, self.dx, self.dy = x, y, dx, dy

def main():
    all = []
    for i in range(100000):
        all.append(Particle(float(i % 100), float(i % 37), 1.5, -0.5))
    for step in range(100):
        for p in all:
            p.x += p.dx
            p.y += p.dy
            if p.x > 100.0 or p.x < 0.0:
                p.dx = -p.dx
            if p.y > 100.0 or p.y < 0.0:
                p.dy = -p.dy
    total = 0.0
    for p in all:
        total += p.x + p.y
    print(int(total))

main()
