#include <stdio.h>
int start_thread(void);
int main(void)
{
    printf("main: start_thread %d\n", start_thread());
    return 0;
}
