/*
 * System measurements for the web server, part of init.c.
 *
 *   /api/status             current values
 *   /api/history?since=N    the last half hour, one sample every two seconds
 *
 * Everything comes from /proc and /sys. What the box cannot tell is null in the JSON.
 * Uses fixed buffers only, and no 64-bit division (that would need a C library).
 */
#include <asm/statfs.h>

#define STEP_MS 2000
#define KEEP    900             /* samples: half an hour */
#define MAX_IFS 4

struct sample { unsigned int cpu, used, rx, tx; };      /* 0.1 %, kB, bytes/s, bytes/s */

static struct sample history[KEEP];
static unsigned int samples;                            /* taken since start-up */
static long long sample_next, sample_last;
static unsigned int cpu_busy, cpu_total;
static struct netif { char name[16]; unsigned int rx, tx, rx_rate, tx_rate; } netifs[MAX_IFS];

/* ---- Reading ------------------------------------------------------------- */

/* Read the start of a small file. Returns the length, 0 if there is nothing. */
static int slurp(const char *path, char *buf, int size)
{
	int fd = open(path, O_RDONLY), n = 0, r = 0;

	buf[0] = 0;
	if (fd < 0)
		return 0;
	while (n < size - 1 && (r = read(fd, buf + n, size - 1 - n)) > 0)
		n += r;
	close(fd);
	buf[n] = 0;
	return n;
}

/* The text after "key" at the start of a line, without the separator. */
static const char *field(const char *text, const char *key)
{
	int len = strlen(key);

	while (text && *text) {
		if (!strncmp(text, key, len)) {
			text += len;
			while (*text == ' ' || *text == '\t' || *text == ':')
				text++;
			return text;
		}
		text = strchr(text, '\n');
		if (text)
			text++;
	}
	return 0;
}

/* Parse a number and move past it. Large values wrap around, which suits counters. */
static unsigned int number(const char **p)
{
	unsigned int v = 0;

	while (**p == ' ' || **p == '\t')
		(*p)++;
	while (**p >= '0' && **p <= '9')
		v = v * 10 + (*(*p)++ - '0');
	return v;
}

static unsigned int kb(const char *meminfo, const char *key)
{
	const char *p = field(meminfo, key);

	return p ? number(&p) : 0;
}

/* Memory that programs cannot get: everything except what the kernel calls available. */
static unsigned int mem_used(const char *meminfo)
{
	unsigned int total = kb(meminfo, "MemTotal"), avail = kb(meminfo, "MemAvailable");

	if (!avail)
		avail = kb(meminfo, "MemFree") + kb(meminfo, "Buffers") + kb(meminfo, "Cached");
	return avail < total ? total - avail : 0;
}

static unsigned int per_second(unsigned int amount, unsigned int ms)
{
	return amount / ms * 1000 + amount % ms * 1000 / ms;
}

/* Next interface line of /proc/net/dev; *p ends up at its first counter. */
static int next_netif(const char **p, char *name)
{
	const char *line = *p, *colon, *end;
	int n = 0;

	for (; line && *line; line = end ? end + 1 : 0) {
		end = strchr(line, '\n');
		colon = strchr(line, ':');
		if (!colon || (end && colon > end))
			continue;                       /* headings */
		while (*line == ' ')
			line++;
		while (line < colon && n < 15)
			name[n++] = *line++;
		name[n] = 0;
		*p = colon + 1;
		return 1;
	}
	return 0;
}

static const char *next_line(const char *p)
{
	p = strchr(p, '\n');
	return p ? p + 1 : "";
}

/* ---- Sampling ------------------------------------------------------------ */

static void take_sample(unsigned int ms)
{
	static char buf[2048];
	struct sample s = { 0, 0, 0, 0 };
	unsigned int busy = 0, total = 0, v, i, skip, rx, tx;
	const char *p;
	char name[16];

	/* The counters add up to 100 per second: user nice system idle iowait irq softirq steal */
	slurp("/proc/stat", buf, 256);
	p = field(buf, "cpu ");
	for (i = 0; p && i < 8; i++) {
		v = number(&p);
		total += v;
		if (i != 3 && i != 4)
			busy += v;
	}
	if (total != cpu_total && busy >= cpu_busy)
		s.cpu = (busy - cpu_busy) * 1000 / (total - cpu_total);
	if (s.cpu > 1000)
		s.cpu = 1000;
	cpu_busy = busy;
	cpu_total = total;

	slurp("/proc/meminfo", buf, sizeof(buf));
	s.used = mem_used(buf);

	slurp("/proc/net/dev", buf, sizeof(buf));
	for (p = buf; next_netif(&p, name); p = next_line(p)) {
		struct netif *n = 0;

		rx = number(&p);
		for (skip = 0; skip < 7; skip++)
			number(&p);
		tx = number(&p);
		for (i = 0; i < MAX_IFS && !n; i++)
			if (!netifs[i].name[0] || !strcmp(netifs[i].name, name))
				n = &netifs[i];
		if (!n)
			continue;
		if (n->name[0]) {
			n->rx_rate = per_second(rx - n->rx, ms);
			n->tx_rate = per_second(tx - n->tx, ms);
		}
		strcpy(n->name, name);
		n->rx = rx;
		n->tx = tx;
		if (strcmp(name, "lo")) {
			s.rx += n->rx_rate;
			s.tx += n->tx_rate;
		}
	}

	if (!sample_last)
		return;                                 /* the first time only sets the start values */
	/* After a delay, repeat the average so that the time line stays right */
	do {
		history[samples++ % KEEP] = s;
		sample_next += STEP_MS;
	} while (sample_next <= sample_last + ms);
}

/* Sample when it is due. Returns the time until the next call in ms. */
static int metrics_timer(void)
{
	long long now = now_ms();

	if (now >= sample_next) {
		if (!sample_last)
			sample_next = now + STEP_MS;
		take_sample(sample_last ? (unsigned int)(now - sample_last) : 1);
		sample_last = now;
	}
	return sample_next > now ? (int)(sample_next - now) : 1;
}

/* ---- JSON ---------------------------------------------------------------- */

static struct { int fd, n, failed; char buf[1400]; } out;

static void out_flush(void)
{
	if (out.n && !out.failed && send_all(out.fd, out.buf, out.n))
		out.failed = 1;
	out.n = 0;
}

static void put(const char *s)
{
	while (*s) {
		if (out.n == sizeof(out.buf))
			out_flush();
		out.buf[out.n++] = *s++;
	}
}

static void put_num(unsigned int v)
{
	put(utoa(v));
}

static void put_tenths(unsigned int v)
{
	put_num(v / 10);
	put(".");
	put_num(v % 10);
}

/* A quoted string, up to the end of the line */
static void put_str(const char *s)
{
	char c[3] = { 0, 0, 0 };

	if (!s || !*s || *s == '\n') {
		put("null");
		return;
	}
	put("\"");
	for (; *s && *s != '\n'; s++) {
		if (s[0] == ' ' && s[1] == ' ')
			continue;
		c[0] = *s == '"' || *s == '\\' ? '\\' : *s < ' ' || *s > '~' ? '?' : *s;
		c[1] = c[0] == '\\' ? *s : 0;
		put(c);
	}
	put("\"");
}

/* Copy a decimal number as it is (it may not fit in 32 bits), or null. Moves past it. */
static void put_digits(const char **p)
{
	char c[2] = { 0, 0 };
	int n = 0;

	while (p && *p && **p == ' ')
		(*p)++;
	while (p && *p && ((**p >= '0' && **p <= '9') || (n && **p == '.')) && n++ < 24) {
		c[0] = *(*p)++;
		put(c);
	}
	if (!n)
		put("null");
}

static void put_ip(unsigned int a)
{
	int i;

	if (!a) {
		put("null");
		return;
	}
	put("\"");
	for (i = 0; i < 4; i++, a >>= 8) {
		put_num(a & 255);
		put(i < 3 ? "." : "\"");
	}
}

/* The contents of /sys/class/net/<name>/<file> */
static const char *net_file(const char *name, const char *file)
{
	static char buf[64];
	char path[80];

	strcpy(path, "/sys/class/net/");
	strcpy(path + strlen(path), name);
	strcpy(path + strlen(path), "/");
	strcpy(path + strlen(path), file);
	slurp(path, buf, sizeof(buf));
	return buf;
}

static void put_net_num(const char *key, const char *name, const char *file)
{
	const char *p = net_file(name, file);

	put(key);
	put_digits(&p);
}

static unsigned int net_addr(const char *name, int cmd)
{
	struct ifreq_ r;
	int fd = my_syscall3(__NR_socket, AF_INET_, SOCK_DGRAM_, 0), ret;

	if (fd < 0)
		return 0;
	memset(&r, 0, sizeof(r));
	strcpy(r.name, name);
	ret = my_syscall3(__NR_ioctl, fd, cmd, &r);
	close(fd);
	return ret < 0 ? 0 : r.addr.addr;
}

/* Default route from /proc/net/route: "eth0 00000000 0101A8C0 ..." */
static unsigned int gateway(void)
{
	char buf[1024];
	const char *p;
	unsigned int v, i;

	slurp("/proc/net/route", buf, sizeof(buf));
	for (p = next_line(buf); *p; p = next_line(p)) {
		const char *t = strchr(p, '\t');

		if (!t || strncmp(t, "\t00000000\t", 10))
			continue;
		for (v = i = 0, t += 10; i < 8 && t[i] > ' '; i++)
			v = v << 4 | (t[i] <= '9' ? t[i] - '0' : (t[i] | 32) - 'a' + 10);
		if (v)
			return v;
	}
	return 0;
}

static unsigned int count_processes(void)
{
	char buf[1024] __attribute__((aligned(8)));
	unsigned int count = 0;
	int fd = open("/proc", O_RDONLY | O_DIRECTORY), n, i;

	while (fd >= 0 && (n = getdents64(fd, (void *)buf, sizeof(buf))) > 0)
		for (i = 0; i < n; i += ((struct linux_dirent64 *)(buf + i))->d_reclen) {
			const char *name = ((struct linux_dirent64 *)(buf + i))->d_name;

			count += name[0] >= '1' && name[0] <= '9';
		}
	if (fd >= 0)
		close(fd);
	return count;
}

static void put_cpu(void)
{
	char buf[1536];
	const char *p;
	unsigned int cores = 0, i;

	put("\"cpu\":{\"usagePercent\":");
	if (samples)
		put_tenths(history[(samples - 1) % KEEP].cpu);
	else
		put("null");

	slurp("/proc/loadavg", buf, sizeof(buf));
	put(",\"load\":[");
	for (p = buf, i = 0; i < 3; i++) {
		put_digits(&p);
		put(i < 2 ? "," : "]");
	}

	/* Millidegrees. The box has no driver for a sensor, so this is null there. */
	put(",\"temperatureC\":");
	if (slurp("/sys/class/thermal/thermal_zone0/temp", buf, 32) ||
	    slurp("/sys/class/hwmon/hwmon0/temp1_input", buf, 32)) {
		p = buf;
		put_tenths(number(&p) / 100);
	} else {
		put("null");
	}

	slurp("/proc/cpuinfo", buf, sizeof(buf));
	for (p = buf; (p = field(p, "processor")); p = next_line(p))
		cores++;
	put(",\"cores\":");
	put_num(cores);
	put(",\"model\":");
	put_str(field(buf, "cpu model"));
	put(",\"instructionSet\":");
	put_str(field(buf, "isa"));
	put(",\"bogoMips\":");
	p = field(buf, "BogoMIPS");
	put_digits(&p);
	put("}");
}

static void put_memory(const char *meminfo)
{
	unsigned int total = kb(meminfo, "MemTotal"), used = mem_used(meminfo);

	put("\"memory\":{\"totalKb\":");
	put_num(total);
	put(",\"usedKb\":");
	put_num(used);
	put(",\"freeKb\":");
	put_num(kb(meminfo, "MemFree"));
	put(",\"availableKb\":");
	put_num(total - used);
	put(",\"cachedKb\":");
	put_num(kb(meminfo, "Cached"));
	put(",\"buffersKb\":");
	put_num(kb(meminfo, "Buffers"));
	put(",\"usedPercent\":");
	put_tenths(total ? used * 1000 / total : 0);
	put("}");
}

static void put_network(void)
{
	static const char *const keys[] = {     /* columns of /proc/net/dev; 0 = not used */
		"rxBytes", "rxPackets", "rxErrors", "rxDropped", 0, 0, 0, 0,
		"txBytes", "txPackets", "txErrors", "txDropped",
	};
	static char buf[2048];
	const char *p = buf;
	char name[16];
	unsigned int i, first = 1;

	slurp("/proc/net/dev", buf, sizeof(buf));
	put("\"network\":{\"gateway\":");
	put_ip(gateway());
	put(",\"interfaces\":[");
	for (; next_netif(&p, name); p = next_line(p), first = 0) {
		put(first ? "{\"name\":" : ",{\"name\":");
		put_str(name);
		put(",\"ip\":");
		put_ip(net_addr(name, SIOCGIFADDR_));
		put(",\"netmask\":");
		put_ip(net_addr(name, 0x891b));
		put(",\"mac\":");
		put_str(net_file(name, "address"));
		put(",\"state\":");
		put_str(net_file(name, "operstate"));
		put(",\"duplex\":");
		put_str(net_file(name, "duplex"));
		put_net_num(",\"speedMbps\":", name, "speed");
		put_net_num(",\"mtu\":", name, "mtu");
		for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
			if (!keys[i]) {
				number(&p);
				continue;
			}
			put(",\"");
			put(keys[i]);
			put("\":");
			put_digits(&p);
		}
		for (i = 0; i < MAX_IFS && strcmp(netifs[i].name, name); i++)
			;
		put(",\"rxRate\":");
		put_num(i < MAX_IFS ? netifs[i].rx_rate : 0);
		put(",\"txRate\":");
		put_num(i < MAX_IFS ? netifs[i].tx_rate : 0);
		put("}");
	}
	put("]}");
}

static void put_system(void)
{
	struct utsname u;
	char buf[1024];
	const char *p;

	memset(&u, 0, sizeof(u));
	uname(&u);
	put("\"system\":{\"hostname\":");
	put_str(u.nodename);
	slurp("/proc/cpuinfo", buf, sizeof(buf));
	put(",\"machine\":");
	put_str(field(buf, "machine"));
	put(",\"architecture\":");
	put_str(u.machine);
	put(",\"kernel\":");
	put_str(u.release);
	put(",\"kernelBuild\":");
	put_str(u.version);
	put(",\"processes\":");
	put_num(count_processes());
	put(",\"running\":");                           /* loadavg: "0.00 0.00 0.00 1/18 26" */
	slurp("/proc/loadavg", buf, sizeof(buf));
	p = strchr(buf, '/');
	while (p && p > buf && p[-1] >= '0' && p[-1] <= '9')
		p--;
	put_digits(&p);
	put("}");
}

static unsigned int blocks_kb(unsigned long long blocks, unsigned int size)
{
	return size >= 1024 ? (unsigned int)blocks * (size / 1024) : (unsigned int)blocks / (1024 / size);
}

static void put_filesystems(void)
{
	static char buf[2048];
	char *line = buf, *end, *mount, *type;
	struct statfs64 s;
	int first = 1;

	slurp("/proc/mounts", buf, sizeof(buf));
	put("\"filesystems\":[");
	for (; line && *line; line = end ? end + 1 : 0) {
		end = strchr(line, '\n');
		mount = strchr(line, ' ');
		type = mount ? strchr(mount + 1, ' ') : 0;
		if (!type)
			break;
		*mount++ = 0;
		*type++ = 0;
		*strchr(type, ' ') = 0;
		memset(&s, 0, sizeof(s));
		if (my_syscall3(__NR_statfs64, mount, sizeof(s), &s) < 0 || !s.f_blocks || !s.f_bsize)
			continue;                       /* proc, sysfs: nothing is stored there */
		put(first ? "{\"mount\":" : ",{\"mount\":");
		first = 0;
		put_str(mount);
		put(",\"device\":");
		put_str(line);
		put(",\"type\":");
		put_str(type);
		put(",\"totalKb\":");
		put_num(blocks_kb(s.f_blocks, s.f_bsize));
		put(",\"usedKb\":");
		put_num(blocks_kb(s.f_blocks - s.f_bfree, s.f_bsize));
		put(",\"availableKb\":");
		put_num(blocks_kb(s.f_bavail, s.f_bsize));
		put("}");
	}
	put("]");
}

static void send_status(int fd)
{
	static char mem[2048];
	char up[32];
	const char *p = up;

	out.fd = fd;
	out.n = out.failed = 0;
	slurp("/proc/uptime", up, sizeof(up));
	slurp("/proc/meminfo", mem, sizeof(mem));

	/* The first four are what version 1.0 returned */
	put("{\"uptime\":");
	put_num(number(&p));
	put(",\"memTotalKb\":");
	put_num(kb(mem, "MemTotal"));
	put(",\"memFreeKb\":");
	put_num(kb(mem, "MemFree"));
	put(",\"requests\":");
	put_num(requests);
	put(",\"sample\":");
	put_num(samples);
	put(",");
	put_cpu();
	put(",");
	put_memory(mem);
	put(",");
	put_network();
	put(",");
	put_system();
	put(",");
	put_filesystems();
	put("}\n");
	out_flush();
}

static void put_series(const char *key, int which, unsigned int from)
{
	unsigned int i;

	put(key);
	for (i = from; i < samples && !out.failed; i++) {
		struct sample *s = &history[i % KEEP];

		if (i > from)
			put(",");
		if (which == 0)
			put_tenths(s->cpu);
		else
			put_num(which == 1 ? s->used : which == 2 ? s->rx : s->tx);
	}
	put("]");
}

/* Samples after number "since"; at most the last KEEP */
static void send_history(int fd, unsigned int since)
{
	unsigned int from = samples > KEEP ? samples - KEEP : 0;

	if (since > from && since <= samples)
		from = since;
	out.fd = fd;
	out.n = out.failed = 0;
	put("{\"intervalMs\":");
	put_num(STEP_MS);
	put(",\"from\":");
	put_num(from);
	put(",\"to\":");
	put_num(samples);
	put_series(",\"cpuPercent\":[", 0, from);
	put_series(",\"memUsedKb\":[", 1, from);
	put_series(",\"rxRate\":[", 2, from);
	put_series(",\"txRate\":[", 3, from);
	put("}\n");
	out_flush();
}
