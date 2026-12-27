#include <cstdio>
#include <vector>

struct Particle {
    double x, y, dx, dy;
};

int main() {
    const int count = 100000;
    std::vector<Particle> all;
    all.reserve((size_t)count);
    for (int i = 0; i < count; i++) {
        all.push_back(Particle{(double)(i % 100), (double)(i % 37), 1.5, -0.5});
    }
    for (int step = 0; step < 100; step++) {
        for (int i = 0; i < count; i++) {
            all[i].x += all[i].dx;
            all[i].y += all[i].dy;
            if (all[i].x > 100.0 || all[i].x < 0.0) all[i].dx = -all[i].dx;
            if (all[i].y > 100.0 || all[i].y < 0.0) all[i].dy = -all[i].dy;
        }
    }
    double sum = 0.0;
    for (int i = 0; i < count; i++) sum += all[i].x + all[i].y;
    std::printf("%lld\n", (long long)sum);
    return 0;
}
