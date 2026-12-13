/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ohos_crt_start.c - Minimal AArch64 HarmonyOS NEXT musl PIE entry (_start)
 * with BTI landing pad and zero external CRT object dependencies.
 */

#if defined(__aarch64__) && defined(__OHOS__)

int main(int argc, char **argv, char **envp);
int __libc_start_main(
	int (*main_fn)(int, char **, char **),
	int argc,
	char **argv,
	void (*init_fn)(void),
	void (*fini_fn)(void),
	void (*ldso_fini)(void));

__attribute__((used, visibility("hidden")))
void __xr_ufs_fiemap_start_c(long *sp)
{
	int argc = (int)sp[0];
	char **argv = (char **)(sp + 1);

	__libc_start_main(main, argc, argv, 0, 0, 0);
	for (;;) {
		/* EL0-safe exit_group(127) (avoid privileged wfi SIGILL) */
		register long x0 __asm__("x0") = 127;
		register long x8 __asm__("x8") = 94; /* __NR_exit_group on arm64 */
		__asm__ volatile("svc #0" :: "r"(x0), "r"(x8) : "memory");
		__asm__ volatile("brk #0" ::: "memory");
	}
}

__asm__(
	".text\n"
	".global _start\n"
	".type _start, %function\n"
	"_start:\n"
	"    bti c\n"
	"    mov x29, #0\n"
	"    mov x30, #0\n"
	"    mov x0, sp\n"
	"    and sp, x0, #0xfffffffffffffff0\n"
	"    b __xr_ufs_fiemap_start_c\n"
	".size _start, .-_start\n"
);

#endif
