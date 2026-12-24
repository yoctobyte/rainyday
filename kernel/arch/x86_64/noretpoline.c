/* Rainyday x86-64, the pxx build: no retpolines (pxx cannot yet compile an
   indirect branch as a thunk call), so spectre_v2 says so (0163; gcc's
   build has retpoline.S) */
const int kernel_retpolines = 0;

void cpu_rsb_fill(void)
{
}
