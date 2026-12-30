static __attribute__((noinline)) int twin(int v) { return v * 3 + 1; }

int twin_a(int v) { return twin(v) + 1; }
