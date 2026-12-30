/*
 * Ubuntu's libgcc is built for MIPS32 r2, but the box's processor is r1.
 * These replace the pieces of libgcc that BusyBox uses and that contain r2 instructions.
 */
typedef unsigned long long u64;

u64 __fixunsdfdi(double d)
{
	unsigned int hi, lo;

	if (!(d > 0))
		return 0;
	hi = (unsigned int)(d / 4294967296.0);
	lo = (unsigned int)(d - hi * 4294967296.0);
	return (u64)hi << 32 | lo;
}

long long __fixdfdi(double d)
{
	return d < 0 ? -(long long)__fixunsdfdi(-d) : (long long)__fixunsdfdi(d);
}

/* GCC would turn these back into calls to themselves without the volatile */
unsigned int __bswapsi2(unsigned int x)
{
	volatile unsigned int v = x;

	return v << 24 | (v & 0xff00) << 8 | (v >> 8 & 0xff00) | v >> 24;
}

u64 __bswapdi2(u64 x)
{
	return (u64)__bswapsi2((unsigned int)x) << 32 | __bswapsi2((unsigned int)(x >> 32));
}