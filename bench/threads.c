#include <stdio.h>
#include <windows.h>

static long long count_primes(long long first, long long last) {
    long long found = 0;
    long long n = first;
    while (n < last) {
        int prime = n > 1;
        long long d = 2;
        while (d * d <= n) {
            if (n % d == 0) {
                prime = 0;
                break;
            }
            d++;
        }
        if (prime) found++;
        n += 4;
    }
    return found;
}

typedef struct {
    long long first;
    long long result;
} Job;

static DWORD WINAPI worker(LPVOID argument) {
    Job *job = (Job *)argument;
    job->result = count_primes(job->first, 3000000);
    return 0;
}

int main(void) {
    Job jobs[4];
    HANDLE threads[4];
    for (int i = 0; i < 4; i++) {
        jobs[i].first = i;
        jobs[i].result = 0;
        threads[i] = CreateThread(NULL, 0, worker, &jobs[i], 0, NULL);
        if (!threads[i]) return 1;
    }
    WaitForMultipleObjects(4, threads, TRUE, INFINITE);
    long long total = 0;
    for (int i = 0; i < 4; i++) {
        total += jobs[i].result;
        CloseHandle(threads[i]);
    }
    printf("%lld\n", total);
    return 0;
}
