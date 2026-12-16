/* Test helper: attach mtd<argv1> to UBI with VID header offset 2048.
 * Needed only in the emulator, where the simulated NAND supports sub-pages
 * (default offset 512) and this busybox's "ubiattach -O" is broken.
 * Freestanding: arm-linux-gnu-gcc -nostdlib -static -O2 -marm ubiatt.c -o ubiatt
 */
struct req { int ubi_num, mtd_num, vid_hdr_offset; short max_beb; signed char pad[10]; };
static long sc(long n, long a, long b, long c)
{
	register long r7 __asm__("r7") = n, r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
	return r0;
}
void start_c(long *sp)
{
	struct req r = { -1, 0, 2048, 0, {0} };
	const char *a = sp[0] > 1 ? (const char *)sp[2] : "0";
	long fd, rc;
	while (*a) r.mtd_num = r.mtd_num * 10 + (*a++ - '0');
	fd = sc(5, (long)"/dev/ubi_ctrl", 2, 0);
	rc = fd < 0 ? fd : sc(54, fd, 0x40186f40, (long)&r);	/* UBI_IOCATT */
	sc(1, rc < 0 ? 1 : 0, 0, 0);
}
__asm__(".globl _start\n_start: mov r0, sp\n bl start_c\n");
