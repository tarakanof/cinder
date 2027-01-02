#include "emulate.h"

int twins(int v);
int long_loop(int n);

int main(void)
{
    load();
    int a = (int)call(NULL, SYM_twins, 7, 0, 0), b = (int)call(NULL, SYM_long_loop, 40, 0, 0);
    if (a == twins(7) && b == long_loop(40)) return 0;
    printf("cost: FAIL translated twins %d, long loop %d; natively %d, %d\n", a, b, twins(7), long_loop(40));
    return 1;
}
