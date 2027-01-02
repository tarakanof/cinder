static __attribute__((noinline)) int twin(int v) { return v * 5 + 2; }

int twin_a(int v);

#define MIX(k) if (v & (1u << (k))) v = v * (2 * (k) + 3) + (unsigned)i; else v ^= v >> ((k) + 1);
#define MIX4(k) MIX(k) MIX(k + 1) MIX(k + 2) MIX(k + 3)

int long_loop(int n)
{
    unsigned sum = 0;
    for (int i = 0; i < n; i++) {
        unsigned v = (unsigned)i * 77 + 5;
        MIX4(0) MIX4(4) MIX4(8) MIX4(12)
        sum += v;
    }
    return (int)sum;
}

int twins(int v) { return twin_a(v) * 100 + twin(v); }

int main(void) { return twins(1) + long_loop(9); }
