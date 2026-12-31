/*
 * The box's own program: init (process 1), a small static web server and two commands.
 * Built with the kernel's nolibc headers, so it needs no C library.
 *
 * Serves files from /www, plus /api/status and /api/history (JSON, see metrics.h).
 * Read-only by design.
 * Gets its address by DHCP and keeps trying for as long as it takes, so it
 * also comes up when the router starts later than the box.
 * As init it also keeps a command line (BusyBox) running on the serial console.
 * Under the name "website" it shows the address; "fixed-ip <a.b.c.d>" sets one.
 *
 * For testing on a PC: ./init <port> <www directory>
 */
#include <linux/if_ether.h>

#define AF_INET_      2
#define SOCK_STREAM_  2       /* MIPS swaps STREAM and DGRAM */
#define SOCK_DGRAM_   1
#define MSG_NOSIGNAL_ 0x4000
#define SIOCGIFADDR_  0x8915
#define SIOCSIFADDR_  0x8916
#define SIOCSIFNETMASK_ 0x891c

struct sin { unsigned short family, port; unsigned int addr; char pad[8]; };
struct ifreq_ { char name[16]; struct sin addr; };

#define FIXED "/run/fixed-ip"     /* exists: the address was set by hand */

#ifndef SHELL
#define SHELL "/bin/sh"           /* the HDMI version puts hdmi-term in between */
#endif

static const char *www = "/www";
static unsigned int requests;

static int fixed(void)
{
	return my_syscall2(__NR_access, FIXED, 0) == 0;
}

static int ifaddr(int cmd, unsigned int *addr)
{
	struct ifreq_ r;
	int fd = my_syscall3(__NR_socket, AF_INET_, SOCK_DGRAM_, 0), ret;

	if (fd < 0)
		return -1;
	memset(&r, 0, sizeof(r));
	strcpy(r.name, "eth0");
	r.addr.family = AF_INET_;
	r.addr.addr = *addr;
	ret = my_syscall3(__NR_ioctl, fd, cmd, &r);
	close(fd);
	*addr = r.addr.addr;
	return ret;
}

/* ---- DHCP client ------------------------------------------------------- */

struct dhcp_msg {
	unsigned char op, htype, hlen, hops;
	unsigned int xid;
	unsigned short secs, flags;
	unsigned int ciaddr, yiaddr, siaddr, giaddr;
	unsigned char chaddr[16], sname[64], file[128], cookie[4], opt[308];
};

enum { OFF, DISCOVER, REQUEST, BOUND };

static struct {
	int fd, state, tries;
	unsigned int xid, ip, server, lease;
	long long next, expires;        /* ms */
	unsigned char mac[6];
} dhcp = { .fd = -1 };

static int print_ip(void);

static void set_router(unsigned int router)
{
	struct {                                /* struct rtentry */
		unsigned int pad1;
		struct sin dst, gateway, mask;
		unsigned short flags;
		short pad2;
		unsigned int pad3, pad4;
		short metric;
		char *dev;
		unsigned int mtu, window;
		unsigned short irtt;
	} rt;
	int fd = my_syscall3(__NR_socket, AF_INET_, SOCK_DGRAM_, 0);

	memset(&rt, 0, sizeof(rt));
	rt.dst.family = rt.gateway.family = rt.mask.family = AF_INET_;
	rt.gateway.addr = router;
	rt.flags = 3;                           /* up, gateway */
	my_syscall3(__NR_ioctl, fd, 0x890b, &rt);
	close(fd);
}

/* `list` holds the addresses of up to three name servers */
static void save_dns(const unsigned char *list, int len)
{
	int fd = open("/etc/resolv.conf", O_WRONLY | O_CREAT | O_TRUNC, 0644), i, k;
	FILE *f = fd < 0 ? 0 : fdopen(fd, "w");

	if (!f)
		return;
	for (i = 0; i + 4 <= len && i < 12; i += 4) {
		fprintf(f, "nameserver ");
		for (k = 0; k < 4; k++)
			fprintf(f, "%d%c", list[i + k], k < 3 ? '.' : '\n');
	}
	fclose(f);
}

static long long now_ms(void)
{
	long long t[2] = { 0, 0 };

	my_syscall2(__NR_clock_gettime64, 1, t);
	return t[0] * 1000 + (unsigned int)t[1] / 1000000;
}

static void dhcp_send(void)
{
	struct sin to = { AF_INET_, 0x4300, 0xffffffff, "" };   /* port 67 */
	struct dhcp_msg m;
	unsigned char *o = m.opt;

	memset(&m, 0, sizeof(m));
	m.op = m.htype = 1;
	m.hlen = 6;
	m.xid = dhcp.xid;
	m.flags = dhcp.state == BOUND ? 0 : 0x0080;     /* please answer by broadcast */
	m.ciaddr = dhcp.state == BOUND ? dhcp.ip : 0;
	memcpy(m.chaddr, dhcp.mac, 6);
	memcpy(m.cookie, "\x63\x82\x53\x63", 4);
	*o++ = 53; *o++ = 1; *o++ = dhcp.state == DISCOVER ? 1 : 3;
	if (dhcp.state == REQUEST) {
		*o++ = 50; *o++ = 4; memcpy(o, &dhcp.ip, 4); o += 4;
		*o++ = 54; *o++ = 4; memcpy(o, &dhcp.server, 4); o += 4;
	}
	*o++ = 12; *o++ = 7; memcpy(o, "hmb2260", 7); o += 7;
	*o++ = 55; *o++ = 5; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 51; *o++ = 54;
	*o++ = 255;
	my_syscall6(__NR_sendto, dhcp.fd, &m, sizeof(m), 0, &to, sizeof(to));
}

static void dhcp_restart(void)
{
	unsigned int none = 0;

	ifaddr(SIOCSIFADDR_, &none);
	dhcp.state = DISCOVER;
	dhcp.tries = 0;
	dhcp.next = now_ms();
}

static void dhcp_start(void)
{
	struct { char name[16]; unsigned short v[8]; } r;
	struct sin me = { AF_INET_, 0x4400, 0, "" };            /* port 68 */
	int one = 1;

	dhcp.fd = my_syscall3(__NR_socket, AF_INET_, SOCK_DGRAM_, 0);
	memset(&r, 0, sizeof(r));
	strcpy(r.name, "eth0");
	if (my_syscall3(__NR_ioctl, dhcp.fd, 0x8927, &r) < 0) {  /* hardware address */
		printf("No network device\n");
		return;
	}
	memcpy(dhcp.mac, &r.v[1], 6);
	memcpy(&dhcp.xid, dhcp.mac + 2, 4);
	dhcp.xid ^= (unsigned int)now_ms() << 8;
	memset(r.v, 0, sizeof(r.v));
	r.v[0] = 1;                                              /* interface up */
	my_syscall3(__NR_ioctl, dhcp.fd, 0x8914, &r);
	my_syscall5(__NR_setsockopt, dhcp.fd, 0xffff, 0x20, &one, sizeof(one)); /* broadcast */
	my_syscall5(__NR_setsockopt, dhcp.fd, 0xffff, 25, r.name, 5);           /* eth0 only */
	my_syscall3(__NR_bind, dhcp.fd, &me, sizeof(me));
	printf("Waiting for an address from the router\n");
	dhcp_restart();
}

/* Send what is due. Returns the time until the next call in ms. */
static int dhcp_timer(void)
{
	long long now = now_ms(), wait;

	if (dhcp.state != OFF && fixed())
		dhcp.state = OFF;
	if (dhcp.state == OFF)
		return -1;
	if (now >= dhcp.next) {
		if (dhcp.state == BOUND && now >= dhcp.expires) {
			printf("The router no longer answers; asking for a new address\n");
			dhcp_restart();
		} else if (dhcp.state == REQUEST && dhcp.tries >= 4) {
			dhcp.state = DISCOVER;
			dhcp.tries = 0;
		}
		if (dhcp.state != BOUND && !dhcp.tries)
			dhcp.xid++;
		dhcp_send();
		if (dhcp.state == BOUND)
			dhcp.next = now + dhcp.lease * 125LL + 1000;    /* an eighth of the lease */
		else
			dhcp.next = now + (dhcp.tries < 3 ? 1000 << dhcp.tries : 8000);
		dhcp.tries++;
	}
	wait = dhcp.next - now;
	return wait > 60000 ? 60000 : wait < 1 ? 1 : (int)wait;
}

static void dhcp_receive(void)
{
	struct dhcp_msg m;
	unsigned int mask = 0x00ffffff, server = 0, lease = 3600, old = 0, router = 0;
	const unsigned char *dns = 0;
	int n = my_syscall4(__NR_recv, dhcp.fd, &m, sizeof(m), 0x40), i, type = 0;
	int end = n - (int)((char *)m.opt - (char *)&m);
	const char *cap = getenv("leasecap");                   /* for tests */

	if (dhcp.state == OFF || fixed())
		return;
	if (end < 3 || m.op != 2 || m.xid != dhcp.xid || memcmp(m.chaddr, dhcp.mac, 6) ||
	    memcmp(m.cookie, "\x63\x82\x53\x63", 4))
		return;
	for (i = 0; i + 1 < end && m.opt[i] != 255; i += m.opt[i] ? 2 + m.opt[i + 1] : 1) {
		unsigned char *v = m.opt + i + 2;

		if (!m.opt[i] || i + 2 + m.opt[i + 1] > end)
			continue;
		if (m.opt[i] == 53 && m.opt[i + 1] == 1)
			type = v[0];
		if (m.opt[i] == 3 && m.opt[i + 1] >= 4)
			memcpy(&router, v, 4);
		if (m.opt[i] == 6)
			dns = v;
		if (m.opt[i + 1] != 4)
			continue;
		if (m.opt[i] == 1)
			memcpy(&mask, v, 4);
		if (m.opt[i] == 54)
			memcpy(&server, v, 4);
		if (m.opt[i] == 51)
			lease = (unsigned int)v[0] << 24 | v[1] << 16 | v[2] << 8 | v[3];
	}
	if (type == 2 && dhcp.state == DISCOVER && m.yiaddr) {
		dhcp.ip = m.yiaddr;
		dhcp.server = server;
		dhcp.state = REQUEST;
		dhcp.tries = 0;
		dhcp_send();
		dhcp.tries = 1;
		dhcp.next = now_ms() + 2000;
	} else if (type == 5 && (dhcp.state == REQUEST || dhcp.state == BOUND) && m.yiaddr) {
		if (lease > 86400)
			lease = 86400;
		if (lease < 60)
			lease = 60;
		if (cap)
			lease = atoi(cap);
		ifaddr(SIOCGIFADDR_, &old);
		dhcp.ip = m.yiaddr;
		if (old != dhcp.ip) {
			ifaddr(SIOCSIFADDR_, &dhcp.ip);
			ifaddr(SIOCSIFNETMASK_, &mask);
			if (router)
				set_router(router);
			if (dns)
				save_dns(dns, dns[-1]);
			print_ip();
		} else if (cap) {
			printf("Lease renewed\n");
		}
		dhcp.ip = m.yiaddr;
		dhcp.state = BOUND;
		dhcp.lease = lease;
		dhcp.next = now_ms() + lease * 500LL;
		dhcp.expires = now_ms() + lease * 1000LL;
	} else if (type == 6 && dhcp.state != DISCOVER) {
		dhcp_restart();
		dhcp.next += 2000;
	}
}

static int print_ip(void)
{
	unsigned int a = 0;

	if (ifaddr(SIOCGIFADDR_, &a) < 0 || !a) {
		printf("No IP address. Check the cable, or type: fixed-ip 192.168.x.y\n");
		return 1;
	}
	printf("Website: http://%d.%d.%d.%d/\n", a & 255, (a >> 8) & 255,
	       (a >> 16) & 255, a >> 24);
	return 0;
}

static int parse_ip(const char *s, unsigned int *out)
{
	unsigned int addr = 0, i;

	for (i = 0; i < 4; i++) {
		unsigned int v = 0, digits = 0;

		while (*s >= '0' && *s <= '9' && digits < 3) {
			v = v * 10 + (*s++ - '0');
			digits++;
		}
		if (!digits || v > 255 || (i < 3 && *s++ != '.'))
			return -1;
		addr |= v << (8 * i);
	}
	*out = addr;
	return *s ? -1 : 0;
}

/* nolibc has no strstr */
static const char *strstr(const char *s, const char *what)
{
	for (; *s; s++)
		if (!strncmp(s, what, strlen(what)))
			return s;
	return 0;
}

static int send_all(int fd, const char *p, int n)
{
	while (n > 0) {
		int r = my_syscall4(__NR_send, fd, p, n, MSG_NOSIGNAL_);

		if (r <= 0)
			return -1;
		p += r;
		n -= r;
	}
	return 0;
}

static void send_str(int fd, const char *s)
{
	send_all(fd, s, strlen(s));
}

static void header(int fd, const char *status, const char *type)
{
	static const char *const end = "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
	char h[256];

	strcpy(h, "HTTP/1.1 ");
	strcpy(h + strlen(h), status);
	strcpy(h + strlen(h), "\r\nContent-Type: ");
	strcpy(h + strlen(h), type);
	strcpy(h + strlen(h), end);
	send_str(fd, h);
}

#include "metrics.h"

#ifdef FLASH_TOKEN
/* /flash/<token>/<first page>/<page count>: raw records from the read-only driver */
#define REC (2048 + 64 + 4)
static int flash(int fd, const char *url)
{
	static char buf[16 * REC] __attribute__((aligned(4)));
	const char *p = url;
	unsigned int first, count;
	int f, r;

	if (strncmp(p, "/flash/" FLASH_TOKEN "/", sizeof("/flash/" FLASH_TOKEN "/") - 1))
		return -1;
	p += sizeof("/flash/" FLASH_TOKEN "/") - 1;
	first = atoi(p);
	p = strchr(p, '/');
	count = p ? atoi(p + 1) : 0;
	if (first >= 262144 || !count || count > 262144 - first)
		return -1;
	f = open("/dev/flash", O_RDONLY);
	if (f < 0)
		return -1;
	lseek(f, first * REC, SEEK_SET);
	header(fd, "200 OK", "application/octet-stream");
	while (count) {
		unsigned int n = count < 16 ? count : 16;

		r = read(f, buf, n * REC);
		if (r <= 0 || send_all(fd, buf, r))
			break;
		count -= r / REC;
	}
	close(f);
	return 0;
}
#endif

static const char *type_of(const char *path)
{
	static const char *const types[][2] = {
		{ ".html", "text/html; charset=utf-8" }, { ".css", "text/css" },
		{ ".js", "text/javascript" }, { ".svg", "image/svg+xml" },
		{ ".png", "image/png" }, { ".jpg", "image/jpeg" },
		{ ".ico", "image/x-icon" }, { ".txt", "text/plain; charset=utf-8" },
	};
	const char *dot = strrchr(path, '.');
	unsigned int i;

	for (i = 0; dot && i < sizeof(types) / sizeof(types[0]); i++)
		if (!strcmp(dot, types[i][0]))
			return types[i][1];
	return "application/octet-stream";
}

/* Answer one complete request */
static void answer(int fd, char *req)
{
	static char chunk[4096], path[256];
	int r, i, head, file;
	char *url, *query = 0;

	requests++;

	head = !strncmp(req, "HEAD ", 5);
	if (!head && strncmp(req, "GET ", 4)) {
		header(fd, "405 Method Not Allowed", "text/plain");
		send_str(fd, "Only GET is supported\n");
		return;
	}
	url = req + (head ? 5 : 4);
	for (i = 0; url[i] && url[i] != ' ' && url[i] != '\r'; i++)
		if (url[i] == '?' && !query) {
			url[i] = 0;
			query = url + i + 1;
		}
	url[i] = 0;

	if (!strcmp(url, "/api/status") || !strcmp(url, "/api/history")) {
		header(fd, "200 OK", "application/json");
		if (head)
			return;
		if (url[5] == 's')
			send_status(fd);
		else
			send_history(fd, query && !strncmp(query, "since=", 6) ? atoi(query + 6) : 0);
		return;
	}
#ifdef FLASH_TOKEN
	if (!head && !flash(fd, url))
		return;
#endif
	for (i = 0; url[i]; i++)
		if (url[i] == '.' && url[i + 1] == '.')
			break;
	file = -1;
	if (url[0] == '/' && !url[i] && strlen(url) + strlen(www) + 12 < sizeof(path)) {
		strcpy(path, www);
		strcpy(path + strlen(path), url);
		if (path[strlen(path) - 1] == '/')
			strcpy(path + strlen(path), "index.html");
		file = open(path, O_RDONLY);
		if (file < 0 && !strchr(url, '.')) {    /* /dashboard is dashboard.html */
			strcpy(path + strlen(path), ".html");
			file = open(path, O_RDONLY);
		}
	}
	r = file < 0 ? -1 : read(file, chunk, sizeof(chunk));
	if (r < 0) {
		header(fd, "404 Not Found", "text/plain");
		send_str(fd, "Not found\n");
	} else {
		header(fd, "200 OK", type_of(path));
		while (!head && r > 0 && !send_all(fd, chunk, r))
			r = read(file, chunk, sizeof(chunk));
	}
	if (file >= 0)
		close(file);
}

/*
 * Requests may arrive slowly or not at all (browsers open spare connections), so several
 * are collected side by side. Only a complete request is answered.
 */
#define CONNS   8
#define TIMEOUT 5000            /* ms for the request to arrive */

static struct conn { int fd, n; long long expires; char req[2048]; } conns[CONNS];

static void conn_close(struct conn *c)
{
	my_syscall2(__NR_shutdown, c->fd, 1);
	close(c->fd);
	c->fd = -1;
}

static void conn_open(int fd)
{
	struct timeval timeout = { 3, 0 };
	struct conn *c = &conns[0];
	int i;

	for (i = 0; i < CONNS && c->fd >= 0; i++)       /* a free place, or else the oldest */
		if (conns[i].fd < 0 || conns[i].expires < c->expires)
			c = &conns[i];
	if (c->fd >= 0)
		conn_close(c);
	my_syscall5(__NR_setsockopt, fd, 0xffff, 0x1005, &timeout, sizeof(timeout));   /* sending */
	c->fd = fd;
	c->n = 0;
	c->expires = now_ms() + TIMEOUT;
}

static void conn_read(struct conn *c)
{
	int r = my_syscall4(__NR_recv, c->fd, c->req + c->n, sizeof(c->req) - 1 - c->n, 0x40);

	if (r == -EAGAIN || r == -EINTR)
		return;
	if (r > 0) {
		c->n += r;
		c->req[c->n] = 0;
		/* with very long headers, the first line is enough */
		if (!strstr(c->req, "\r\n\r\n") && c->n < (int)sizeof(c->req) - 1)
			return;
		answer(c->fd, c->req);
	}
	conn_close(c);
}

static int web_server(int on_box, int port)
{
	struct sin addr;
	struct pollfd fds[2 + CONNS];
	int one = 1, ls, i;

	printf("\n*** HMB2260 web server ***\n");
	ls = my_syscall3(__NR_socket, AF_INET_, SOCK_STREAM_, 0);
	my_syscall5(__NR_setsockopt, ls, 0xffff, 4, &one, sizeof(one));
	memset(&addr, 0, sizeof(addr));
	addr.family = AF_INET_;
	addr.port = (unsigned short)((port << 8) | ((port >> 8) & 255));
	if (ls < 0 || my_syscall3(__NR_bind, ls, &addr, sizeof(addr)) < 0 ||
	    my_syscall2(__NR_listen, ls, 16) < 0)
		printf("Could not open port %d\n", port);
	if (on_box)
		dhcp_start();
	else
		printf("Listening on port %d\n", port);

	for (i = 0; i < CONNS; i++)
		conns[i].fd = -1;
	fds[0].fd = ls;
	fds[1].fd = dhcp.fd;
	for (;;) {
		int wait = dhcp_timer(), sample = metrics_timer();
		long long now = now_ms();

		if (wait < 0 || sample < wait)
			wait = sample;
		for (i = 0; i < CONNS; i++) {
			if (conns[i].fd >= 0 && now >= conns[i].expires)
				conn_close(&conns[i]);
			if (conns[i].fd >= 0 && conns[i].expires - now < wait)
				wait = (int)(conns[i].expires - now);
			fds[2 + i].fd = conns[i].fd;
		}
		for (i = 0; i < 2 + CONNS; i++) {
			fds[i].events = POLLIN;
			fds[i].revents = 0;
		}
		/* not poll(): nolibc maps it to ppoll, which this small kernel lacks */
		if (my_syscall3(__NR_poll, fds, 2 + CONNS, wait) <= 0)
			continue;
		if (fds[1].revents)
			dhcp_receive();
		for (i = 0; i < CONNS; i++)
			if (fds[2 + i].revents && conns[i].fd >= 0)
				conn_read(&conns[i]);
		if (fds[0].revents) {
			int fd = my_syscall3(__NR_accept, ls, 0, 0);

			if (fd >= 0)
				conn_open(fd);
		}
	}
	return 0;
}
/* Command "fixed-ip <address> [router]": use this address and stop asking the router. */
static int fixed_ip(int argc, char **argv)
{
	unsigned int addr, router = 0, mask = 0x00ffffff;
	int fd;

	if (argc < 2 || parse_ip(argv[1], &addr) || (argc > 2 && parse_ip(argv[2], &router))) {
		printf("Usage: fixed-ip <address> [router address]\n");
		return 1;
	}
	fd = open(FIXED, O_WRONLY | O_CREAT, 0644);     /* tells the web server's DHCP client */
	if (fd >= 0)
		close(fd);
	if (ifaddr(SIOCSIFADDR_, &addr) < 0 || ifaddr(SIOCSIFNETMASK_, &mask) < 0) {
		printf("Setting the address failed\n");
		return 1;
	}
	if (router) {
		set_router(router);
		save_dns((unsigned char *)&router, 4);
	}
	return print_ip();
}

/* ---- Process 1: starts the web server and the command line, and restarts them ---- */

static void on_terminate(void (*handler)(int))
{
	struct { unsigned int flags; void (*handler)(int); unsigned long mask[4]; } act;

	memset(&act, 0, sizeof(act));
	act.handler = handler;
	my_syscall4(__NR_rt_sigaction, SIGTERM, &act, 0, sizeof(act.mask));
}

static void on_reboot(int sig)
{
	(void)sig;
	printf("Rebooting\n");
	reboot(LINUX_REBOOT_CMD_RESTART);
}

static int start_web(void)
{
	int pid = fork();

	if (pid)
		return pid;
	on_terminate(0);
	return web_server(1, 80);
}

static int start_shell(char **env)
{
	static char *args[] = { "-sh", 0 };             /* the dash makes it read /etc/profile */
	int pid = fork(), fd;

	if (pid)
		return pid;
	setsid();
	fd = open("/dev/ttyS0", O_RDWR);
	if (fd >= 0) {
		my_syscall3(__NR_ioctl, fd, 0x5480, 0);  /* controlling terminal, for Ctrl+C */
		dup2(fd, 0);
		dup2(fd, 1);
		dup2(fd, 2);
		if (fd > 2)
			close(fd);
	}
	execve(SHELL, args, env);
	printf("Could not start the command line\n");
	exit(1);
	return 0;
}

static int run_init(char **env)
{
	int web, shell, pid, fd;

	mount("proc", "/proc", "proc", 0, 0);
	mount("sysfs", "/sys", "sysfs", 0, 0);
	/* Linux may keep many MB of freed memory for quick reuse, which looks like memory in use */
	fd = open("/proc/sys/vm/percpu_pagelist_high_fraction", O_WRONLY);
	if (fd >= 0) {
		write(fd, "500\n", 4);
		close(fd);
	}
	on_terminate(on_reboot);                        /* "reboot" sends SIGTERM */

	web = start_web();
	shell = start_shell(env);
	for (;;) {
		pid = my_syscall4(__NR_wait4, -1, 0, 0, 0);
		if (pid != web && pid != shell) {
			if (pid < 0)
				sleep(1);
			continue;
		}
		sleep(1);
		if (pid == web) {
			printf("The web server stopped; starting it again\n");
			web = start_web();
		} else {
			shell = start_shell(env);
		}
	}
	return 0;
}
int main(int argc, char **argv, char **env)
{
	const char *name = strrchr(argv[0], '/');

	name = name ? name + 1 : argv[0];
	if (getpid() == 1)
		return run_init(env);
	if (!strcmp(name, "website"))
		return print_ip();
	if (!strcmp(name, "fixed-ip"))
		return fixed_ip(argc, argv);
	if (argc == 3) {
		www = argv[2];
		return web_server(0, atoi(argv[1]));
	}
	return 1;
}