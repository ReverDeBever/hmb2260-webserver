/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hdmi-term: one command line, shown both on the HDMI screen and on the serial cable.
 * init starts it instead of the shell. It runs the shell in a pseudo terminal, and copies what
 * the shell prints to /dev/tty1 (the screen) and to the serial console. Typing is done over
 * serial. If HDMI does not work, the serial command line works as usual.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static int hdmi(const char *mode)
{
	int status, pid = fork();

	if (!pid) {
		execl("/bin/hdmi-test", "hdmi-test", "terminal", mode, (char *)NULL);
		_exit(1);
	}
	return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status);
}

/* 0 when the other side is gone */
static int put(int fd, const char *buf, ssize_t len)
{
	while (len > 0) {
		ssize_t n = write(fd, buf, len);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return 0;
		buf += n;
		len -= n;
	}
	return 1;
}

int main(void)
{
	struct termios saved, raw;
	struct winsize size = { .ws_row = 24, .ws_col = 80 };
	struct pollfd p[2];
	char buf[1024];
	int screen = -1, pty, pid, status;
	ssize_t n;

	if (hdmi("1080p") || hdmi("720p"))
		screen = open("/dev/tty1", O_RDWR | O_NOCTTY);
	if (screen >= 0) {
		ioctl(screen, TIOCGWINSZ, &size);
		put(screen, "\033c", 2);	/* empty screen */
	}
	mkdir("/dev/pts", 0755);
	mount("devpts", "/dev/pts", "devpts", 0, "ptmxmode=0666");

	pid = forkpty(&pty, NULL, NULL, &size);
	if (pid < 0)
		perror("hdmi-term: no pseudo terminal, using serial only");
	if (pid <= 0) {
		execl("/bin/sh", "-sh", (char *)NULL);
		_exit(1);
	}

	/* The pseudo terminal handles echo and Ctrl+C, so serial must pass everything on */
	if (!tcgetattr(0, &saved)) {
		raw = saved;
		cfmakeraw(&raw);
		tcsetattr(0, TCSANOW, &raw);
	}
	p[0] = (struct pollfd){ .fd = 0, .events = POLLIN };
	p[1] = (struct pollfd){ .fd = pty, .events = POLLIN };
	for (;;) {
		if (poll(p, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (p[1].revents) {
			n = read(pty, buf, sizeof(buf));
			if (n <= 0)
				break;		/* the shell has ended */
			if (screen >= 0)
				put(screen, buf, n);
			put(1, buf, n);
		}
		if (p[0].revents) {
			n = read(0, buf, sizeof(buf));
			if (n > 0)
				put(pty, buf, n);
			else
				p[0].fd = -1;
		}
	}
	tcsetattr(0, TCSADRAIN, &saved);
	close(pty);
	waitpid(pid, &status, 0);
	return 0;
}
