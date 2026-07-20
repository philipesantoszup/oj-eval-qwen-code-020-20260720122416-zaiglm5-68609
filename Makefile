.PHONY: all
all:
	gcc -Wno-error -Wno-error=int-conversion -Wno-int-conversion -o code main.c buddy.c