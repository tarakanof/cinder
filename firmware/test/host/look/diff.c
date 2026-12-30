#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define N 466

static const char *const POSE[] = {"idle", "sleepy", "working", "waiting", "error", "done", "alert"};

int main(int argc, char **argv)
{
    static uint16_t a[N * N], b[N * N];
    FILE *f = argc == 4 ? fopen(argv[2], "rb") : NULL, *g = f ? fopen(argv[3], "rb") : NULL;
    long sum = 0, most = 0, by[64] = {0};
    int frames = 0, big = 0, big_at = 0, big_frame = 0;
    if (!g) return 2;
    for (; fread(a, sizeof a, 1, f) == 1 && fread(b, sizeof b, 1, g) == 1; frames++) {
        long n = 0;
        for (int i = 0; i < N * N; i++) {
            int r = abs((a[i] >> 11) - (b[i] >> 11)), v = abs((a[i] >> 5 & 63) - (b[i] >> 5 & 63)), l = abs((a[i] & 31) - (b[i] & 31));
            int d = r > v ? r : v;
            d = l > d ? l : d;
            by[d]++;
            n += d > 0;
            if (d > big) big = d, big_at = i, big_frame = frames;
        }
        sum += n;
        if (n > most) most = n;
    }
    if (frames != 84) return 2;
    printf("%s: %d poses, %.0f px a frame differ on average, %ld at most", argv[1], frames, (double)sum / frames, most);
    if (sum) printf("; %.1f%% by one level, largest %d (%s, pose %d, pixel %d,%d)", 100.0 * (double)by[1] / (double)sum, big, POSE[big_frame / 12], big_frame, big_at % N, big_at / N);
    printf("\n ");
    for (int d = 1; d <= big; d++) printf(" %d:%ld", d, by[d]);
    printf(sum ? " (levels off: pixels in all)\n" : " no pixel differs\n");
    return 0;
}
