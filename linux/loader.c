/*
 * RAM loader for the HMB2260. CFE loads this small program over serial; it then
 * receives a compressed kernel in checksummed lines, unpacks it and starts it.
 * It only touches RAM and the serial port.
 *
 * Line formats (each ends with CR), kept under 200 characters for the ESP32 sketch:
 *   L<seq:4 hex><crc32 of the 4 seq digits and the data:8 hex><base64 of up to 138 bytes>
 *   G<lines:4 hex><crc32 of whole image:8 hex>
 *   B<divisor:4 hex><crc32 of those 4 digits:8 hex>
 * Replies: "A<next seq>" (received in order so far), "N<expected seq>" (resend from here),
 * "B<divisor>" (speed changes after this line), "K" (image complete, speed back to 115200).
 * Without a valid line for 3 seconds the loader returns to 115200 by itself.
 *
 * Image: magic, load address, entry address, unpacked size, unpacked crc32, raw deflate data.
 */
typedef unsigned char u8;
typedef unsigned int u32;

#define CHUNK 138
#define ACK_EVERY 8

/* ---- inflate ---------------------------------------------------------- */

struct stream { const u8 *in, *in_end; u8 *out, *out_start, *out_end; u32 bits; int count, bad; };
struct huff { unsigned short count[16], symbol[288]; };

static u32 bits(struct stream *s, int need)
{
	u32 v;

	while (s->count < need) {
		if (s->in == s->in_end) {
			s->bad = 1;
			return 0;
		}
		s->bits |= (u32)*s->in++ << s->count;
		s->count += 8;
	}
	v = s->bits & ((1u << need) - 1);
	s->bits >>= need;
	s->count -= need;
	return v;
}

static void build(struct huff *h, const u8 *len, int n)
{
	unsigned short offs[16];
	int i;

	for (i = 0; i < 16; i++)
		h->count[i] = 0;
	for (i = 0; i < n; i++)
		h->count[len[i]]++;
	h->count[0] = 0;
	offs[0] = offs[1] = 0;
	for (i = 1; i < 15; i++)
		offs[i + 1] = offs[i] + h->count[i];
	for (i = 0; i < n; i++)
		if (len[i])
			h->symbol[offs[len[i]]++] = i;
}

static int decode(struct stream *s, const struct huff *h)
{
	int code = 0, first = 0, index = 0, len;

	for (len = 1; len < 16; len++) {
		int count = h->count[len];

		code |= bits(s, 1);
		if (s->bad)
			return 0;
		if (code - count < first)
			return h->symbol[index + (code - first)];
		index += count;
		first = (first + count) << 1;
		code <<= 1;
	}
	s->bad = 1;
	return 0;
}

int inflate(const u8 *in, u32 in_len, u8 *out, u32 out_len)
{
	static const unsigned short lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
		31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const u8 lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
		4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const unsigned short dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
		193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const u8 order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	static struct huff lit, dist;
	static u8 len[320];
	struct stream s = { in, in + in_len, out, out, out + out_len, 0, 0, 0 };
	int last, type, i, n;

	do {
		last = bits(&s, 1);
		type = bits(&s, 2);
		if (type == 0) {
			s.bits = 0;
			s.count = 0;
			if (s.in_end - s.in < 4)
				return -1;
			n = s.in[0] | s.in[1] << 8;
			s.in += 4;
			if (s.in_end - s.in < n || s.out_end - s.out < n)
				return -1;
			while (n--)
				*s.out++ = *s.in++;
			continue;
		}
		if (type == 1) {
			for (i = 0; i < 288; i++)
				len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
			build(&lit, len, 288);
			for (i = 0; i < 30; i++)
				len[i] = 5;
			build(&dist, len, 30);
		} else if (type == 2) {
			int nlen = bits(&s, 5) + 257, ndist = bits(&s, 5) + 1, ncode = bits(&s, 4) + 4;

			for (i = 0; i < 19; i++)
				len[order[i]] = i < ncode ? bits(&s, 3) : 0;
			build(&lit, len, 19);
			for (i = 0; i < nlen + ndist;) {
				int sym = decode(&s, &lit), prev = 0;

				if (s.bad)
					return -1;
				if (sym < 16) {
					len[i++] = sym;
					continue;
				}
				if (sym == 16) {
					if (!i)
						return -1;
					prev = len[i - 1];
					n = 3 + bits(&s, 2);
				} else {
					n = sym == 17 ? 3 + bits(&s, 3) : 11 + bits(&s, 7);
				}
				if (i + n > nlen + ndist)
					return -1;
				while (n--)
					len[i++] = prev;
			}
			build(&lit, len, nlen);
			build(&dist, len + nlen, ndist);
		} else {
			return -1;
		}
		for (;;) {
			int sym = decode(&s, &lit);
			u32 length, back;

			if (s.bad)
				return -1;
			if (sym < 256) {
				if (s.out == s.out_end)
					return -1;
				*s.out++ = sym;
				continue;
			}
			if (sym == 256)
				break;
			if ((sym -= 257) >= 29)
				return -1;
			length = lbase[sym] + bits(&s, lext[sym]);
			sym = decode(&s, &dist);
			if (s.bad || sym >= 30)
				return -1;
			back = dbase[sym] + bits(&s, sym < 4 ? 0 : (sym >> 1) - 1);
			if (back > (u32)(s.out - s.out_start) || length > (u32)(s.out_end - s.out))
				return -1;
			for (; length; length--, s.out++)
				*s.out = s.out[-(int)back];
		}
	} while (!last && !s.bad);
	return s.bad || s.out != s.out_end ? -1 : 0;
}

/* ---- checksums and text ------------------------------------------------ */

static u32 crc_table[256];

static void crc_init(void)
{
	u32 i, k, c;

	for (i = 0; i < 256; i++) {
		for (c = i, k = 0; k < 8; k++)
			c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
		crc_table[i] = c;
	}
}

/* Continue a checksum; start with 0 */
static u32 crc32_more(u32 crc, const u8 *p, u32 n)
{
	u32 c = ~crc;

	while (n--)
		c = crc_table[(c ^ *p++) & 255] ^ (c >> 8);
	return ~c;
}

u32 crc32(const u8 *p, u32 n)
{
	return crc32_more(0, p, n);
}

static int hex(const char *s, int digits, u32 *out)
{
	u32 v = 0;

	for (; digits; digits--, s++) {
		if (*s >= '0' && *s <= '9')
			v = v << 4 | (*s - '0');
		else if (*s >= 'A' && *s <= 'F')
			v = v << 4 | (*s - 'A' + 10);
		else
			return -1;
	}
	*out = v;
	return 0;
}

static int b64(char c)
{
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	return c == '+' ? 62 : c == '/' ? 63 : -1;
}

/* Decode base64; returns the byte count, or -1. */
static int unbase64(const char *s, int n, u8 *out)
{
	int len = 0, i;

	if (n % 4)
		return -1;
	for (i = 0; i < n; i += 4) {
		int pad = i + 4 == n ? (s[i + 3] == '=') + (s[i + 2] == '=') : 0;
		int a = b64(s[i]), b = b64(s[i + 1]);
		int c = pad > 1 ? 0 : b64(s[i + 2]), d = pad ? 0 : b64(s[i + 3]);

		if ((a | b | c | d) < 0 || len + 3 > CHUNK)
			return -1;
		out[len] = a << 2 | b >> 4;
		out[len + 1] = b << 4 | c >> 2;
		out[len + 2] = c << 6 | d;
		len += 3 - pad;
	}
	return len;
}

/* ---- receiving --------------------------------------------------------- */

struct rx { u8 *buf; u32 max, seq, len; int nak_sent, valid; };

/*
 * Handle one line. Sets reply[0] to 0 when nothing should be sent.
 * Returns 1 once a complete, verified image is in rx->buf.
 */
int handle_line(struct rx *rx, const char *line, int n, char *reply)
{
	static const char digits[] = "0123456789ABCDEF";
	u8 data[CHUNK];
	u32 seq, crc;
	int len, i, ok = 0;

	reply[0] = 0;
	if (n < 13 || (line[0] != 'L' && line[0] != 'G'))
		return 0;       /* noise: the sender times out and resends */
	if (!hex(line + 1, 4, &seq) && !hex(line + 5, 8, &crc)) {
		if (line[0] == 'G') {
			if (seq == rx->seq && crc32(rx->buf, rx->len) == crc)
				return 1;
		} else {
			len = unbase64(line + 13, n - 13, data);
			/* with the number included, a damaged number cannot misplace the data */
			if (len > 0 && crc32_more(crc32((const u8 *)line + 1, 4), data, len) == crc) {
				rx->valid = 1;
				if (seq == rx->seq && rx->len + len <= rx->max) {
					for (i = 0; i < len; i++)
						rx->buf[rx->len++] = data[i];
					rx->seq++;
					rx->nak_sent = 0;
					ok = 1;
				}
			}
		}
	}
	if (ok && rx->seq % ACK_EVERY)
		return 0;
	if (!ok) {
		if (rx->nak_sent && line[0] == 'L' && seq != rx->seq)
			return 0;       /* already asked; skip the rest of this burst */
		rx->nak_sent = 1;
	}
	reply[0] = ok ? 'A' : 'N';
	for (i = 0; i < 4; i++)
		reply[1 + i] = digits[(rx->seq >> (12 - 4 * i)) & 15];
	reply[5] = '\n';
	reply[6] = 0;
	return 0;
}

/* ---- serial link state, separate from the hardware so it can be tested --- */

#define DIV_SAFE 44             /* 81 MHz / 16 / 44 = 115057 baud */

struct link { struct rx rx; char line[256]; int n; u32 div, last_valid, limit; };

/*
 * Handle one received character at time `now`. After sending `reply`, the caller
 * must switch to l->div if it changed. Returns 1 when the image is complete.
 */
int link_char(struct link *l, char c, u32 now, char *reply)
{
	u32 div, crc;
	int n = l->n, i, done;

	reply[0] = 0;
	if (c != '\r' && c != '\n') {
		if (n < (int)sizeof(l->line))
			l->line[l->n++] = c;
		return 0;
	}
	l->n = 0;
	if (n == 13 && l->line[0] == 'B') {
		if (!hex(l->line + 1, 4, &div) && !hex(l->line + 5, 8, &crc) &&
		    crc32((const u8 *)l->line + 1, 4) == crc && div >= 3 && div <= DIV_SAFE) {
			for (i = 0; i < 5; i++)
				reply[i] = l->line[i];
			reply[5] = '\n';
			reply[6] = 0;
			l->div = div;
			l->last_valid = now;
		}
		return 0;
	}
	if (!n)
		return 0;
	l->rx.valid = 0;
	done = handle_line(&l->rx, l->line, n, reply);
	if (l->rx.valid)
		l->last_valid = now;
	if (done) {
		reply[0] = 'K';
		reply[1] = '\n';
		reply[2] = 0;
		l->div = DIV_SAFE;
	}
	return done;
}

/* Call when nothing was received: falls back to the safe speed after a silence. */
void link_idle(struct link *l, u32 now)
{
	if (l->div != DIV_SAFE && now - l->last_valid > l->limit) {
		l->div = DIV_SAFE;
		l->n = 0;
	}
}

/* ---- hardware ---------------------------------------------------------- */

#ifdef __mips__
#define UART(r) (*(volatile u32 *)(0xB0406700u + (r) * 4))
#define IMAGE ((u8 *)0x82000000)
#define IMAGE_MAX 0x01000000u
#define KERNEL_LIMIT 0x81000000u        /* this program starts here */

static void puts_(const char *s)
{
	while (*s) {
		int i;

		while (!(UART(5) & 0x20))
			;
		for (i = 0; i < 14 && *s; i++)
			UART(0) = *s++;
	}
}

static u32 ticks(void)          /* 163.125 MHz */
{
	u32 t;

	__asm__ volatile("mfc0 %0, $9" : "=r"(t));
	return t;
}

static void set_divisor(u32 div)
{
	while (!(UART(5) & 0x40))       /* let the last character out first */
		;
	UART(3) = 0x83;
	UART(0) = div & 255;
	UART(1) = div >> 8;
	UART(3) = 0x03;
	UART(2) = 0x07;
}

static void sync_caches(u32 start, u32 end)
{
	u32 a;

	for (a = start & ~31u; a < end; a += 32)
		__asm__ volatile(".set push\n.set mips32\ncache 0x15, 0(%0)\n.set pop" :: "r"(a));
	__asm__ volatile("sync");
	for (a = start & ~31u; a < end; a += 32)
		__asm__ volatile(".set push\n.set mips32\ncache 0x10, 0(%0)\n.set pop" :: "r"(a));
	__asm__ volatile("sync");
}

void start_kernel(u32 entry) __attribute__((noreturn));

void main_(void)
{
	static struct link l;
	char reply[8];
	u32 div = DIV_SAFE, t;
	const u32 *h = (const u32 *)IMAGE;

	crc_init();
	l.rx.buf = IMAGE;
	l.rx.max = IMAGE_MAX;
	l.div = DIV_SAFE;
	l.limit = 3 * 163125000u;
	UART(2) = 0x07;                 /* enable and clear the serial FIFOs */
	puts_("\r\nHMBLOADER READY\r\n");

	for (;;) {
		int done = 0;

		if (UART(5) & 1) {
			done = link_char(&l, UART(0), ticks(), reply);
			if (reply[0])
				puts_(reply);
		} else {
			link_idle(&l, ticks());
		}
		if (l.div != div) {
			div = l.div;
			set_divisor(div);
		}
		if (done)
			break;
	}

	for (t = ticks(); ticks() - t < 163125000u / 10;)       /* sender changes speed too */
		;
	puts_("Image received, unpacking\r\n");
	if (l.rx.len < 20 || h[0] != 0x31424D48 || (h[1] >> 24) != 0x80 ||
	    h[3] > KERNEL_LIMIT - h[1] ||
	    inflate(IMAGE + 20, l.rx.len - 20, (u8 *)h[1], h[3]) ||
	    crc32((u8 *)h[1], h[3]) != h[4]) {
		puts_("BAD IMAGE\r\n");
		for (;;)
			;
	}
	puts_("Starting Linux\r\n");
	while (!(UART(5) & 0x40))
		;
	sync_caches(h[1], h[1] + h[3]);
	start_kernel(h[2]);
}

__asm__(
	".section .start,\"ax\"\n.set push\n.set noreorder\n.globl _start\n_start:\n"
	"	mfc0 $t0, $12\n	li $t1, ~1\n	and $t0, $t0, $t1\n	mtc0 $t0, $12\n	nop\n	nop\n	nop\n"
	"	la $t0, __bss_start\n	la $t1, _end\n"
	"1:	sw $zero, 0($t0)\n	addiu $t0, $t0, 4\n	sltu $t2, $t0, $t1\n	bnez $t2, 1b\n	nop\n"
	"	li $sp, 0x817ffff0\n	la $t9, main_\n	jr $t9\n	nop\n"
	".globl start_kernel\nstart_kernel:\n"
	"	move $t9, $a0\n	move $a0, $zero\n	move $a1, $zero\n	move $a2, $zero\n	move $a3, $zero\n"
	"	jr $t9\n	nop\n.set pop\n.previous\n");
#endif
