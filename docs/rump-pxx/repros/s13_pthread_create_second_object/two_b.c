#include <pthread.h>
#include <stdio.h>
static void *t(void *a) { (void)a; printf("thread ran\n"); fflush(stdout); return 0; }
int start_thread(void)
{
    pthread_t th;
    int e = pthread_create(&th, 0, t, 0);
    printf("b: pthread_create %d\n", e);
    fflush(stdout);
    pthread_join(th, 0);
    return e;
}
