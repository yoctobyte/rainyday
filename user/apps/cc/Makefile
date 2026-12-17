# cchello (0161), built by w64devkit's make on NOT: gcc for each file (cc1, as, collect2 and ld, processes of
# their own), its tools found on the PATH set here
export PATH := C:/apps/w64devkit/bin
CC = C:/apps/w64devkit/bin/gcc.exe

cchello.exe: main.o sum.o
	$(CC) -o $@ main.o sum.o

%.o: %.c sum.h
	$(CC) -O2 -Wall -c -o $@ $<
