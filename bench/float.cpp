#include <cstdio>

int main() {
    long long total = 0;
    for (int y = 0; y < 400; y++) {
        for (int x = 0; x < 600; x++) {
            double cr = (double)x / 200.0 - 2.0;
            double ci = (double)y / 200.0 - 1.0;
            double a = 0.0, b = 0.0;
            int steps = 0;
            while (steps < 200 && a * a + b * b < 4.0) {
                double next = a * a - b * b + cr;
                b = 2.0 * a * b + ci;
                a = next;
                steps++;
            }
            total += steps;
        }
    }
    std::printf("%lld\n", total);
    return 0;
}
