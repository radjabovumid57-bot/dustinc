#include <stdio.h>
#include <stdlib.h>

typedef struct {
    double x, y, dx, dy;
} Particle;

int main(void) {
    const int count = 100000;
    Particle *all = malloc((size_t)count * sizeof(Particle));
    if (!all) return 1;
    for (int i = 0; i < count; i++) {
        all[i] = (Particle){(double)(i % 100), (double)(i % 37), 1.5, -0.5};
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
    printf("%lld\n", (long long)sum);
    free(all);
    return 0;
}
