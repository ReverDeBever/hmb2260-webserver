/*
 * PC-side test of loader.c: plays the uploader against the real line handler,
 * damaging and dropping lines on the way, then unpacks and checks the result.
 * Usage: test-loader linux.txt vmlinux.bin
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.c"

static char *slurp(const char *path, long *n)
{
	FILE *f = fopen(path, "rb");
	char *p;

	fseek(f, 0, SEEK_END);
	*n = ftell(f);
	rewind(f);
	p = malloc(*n + 1);
	if (fread(p, 1, *n, f) != (size_t)*n)
		exit(2);
	p[*n] = 0;
	fclose(f);
	return p;
}

int main(int argc, char **argv)
{
	static struct rx rx;
	long n, rawlen;
	char *text = slurp(argv[1], &n), *raw = slurp(argv[2], &rawlen), **lines = malloc(70000 * sizeof(char *));
	int count = 0, acked = 0, damaged = 0, sent = 0, done = 0;
	u8 *out;
	u32 *h;

	for (char *p = strtok(text, "\n"); p; p = strtok(0, "\n"))
		lines[count++] = p;
	crc_init();
	rx.max = 0x01000000;
	rx.buf = malloc(rx.max);
	srand(1);

	while (!done) {
		int next = acked, end = acked + 24 < count - 1 ? acked + 24 : count - 1, last = acked == count - 1;

		if (last)
			end = count;
		for (; next < end; next++) {
			char line[256], reply[8];
			int len = strlen(strcpy(line, lines[next])), r = rand() % 200;

			sent++;
			if (r == 0) {                   /* one wrong character */
				line[rand() % len] ^= 1 + rand() % 30;
				damaged++;
			} else if (r == 1) {            /* one lost character */
				memmove(line + 20, line + 21, len - 20);
				len--;
				damaged++;
			} else if (r == 2) {            /* whole line lost */
				damaged++;
				continue;
			}
			if (handle_line(&rx, line, len, reply)) {
				done = 1;
				break;
			}
		}
		acked = rx.seq;     /* what the uploader learns from A/N replies or a timeout */
		if (sent > count * 20) {
			puts("FAIL: no progress");
			return 1;
		}
	}
	h = (u32 *)rx.buf;
	out = malloc(h[3]);
	if (h[3] != rawlen || inflate(rx.buf + 20, rx.len - 20, out, h[3]) || crc32(out, h[3]) != h[4] || memcmp(out, raw, rawlen)) {
		puts("FAIL: unpacked kernel differs");
		return 1;
	}
	/* Broken input must be rejected, not crash */
	for (int i = 0; i < 40; i++) {
		u32 at = 20 + rand() % (rx.len - 20);

		rx.buf[at] ^= 0x55;
		if (!inflate(rx.buf + 20, rx.len - 20, out, h[3]) && crc32(out, h[3]) == h[4]) {
			puts("FAIL: damage not detected");
			return 1;
		}
		rx.buf[at] ^= 0x55;
	}
	printf("PASS: %d lines, %d sent, %d damaged, %ld bytes unpacked\n", count, sent, damaged, rawlen);
	return 0;
}
