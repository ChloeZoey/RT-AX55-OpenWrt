// SPDX-License-Identifier: GPL-2.0-only
/* otioctl IFACE VALUE: SIOCDEVPRIVATE round trip through the test driver. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <linux/sockios.h>

int main(int argc, char **argv)
{
	struct ifreq ifr;
	uint32_t v = argc > 2 ? strtoul(argv[2], 0, 0) : 0;
	int s = socket(AF_INET, SOCK_DGRAM, 0), r;

	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, argc > 1 ? argv[1] : "ot0", IFNAMSIZ - 1);
	ifr.ifr_data = (void *)&v;
	r = ioctl(s, SIOCDEVPRIVATE, &ifr);
	printf("ioctl rc=%d value=%u\n", r, v);
	ifr.ifr_data = (void *)0xc0008000;	/* kernel address: must be refused */
	r = ioctl(s, SIOCDEVPRIVATE, &ifr);
	printf("ioctl with kernel pointer rc=%d (expect -1)\n", r);
	return 0;
}
