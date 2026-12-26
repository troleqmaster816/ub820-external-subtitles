/* engage's External Audio owner (platform/supervisor/engage_bus.c) in tests that do not run its decoder child or
 * pre-main pair: weak stand-ins a test's own definition replaces. */
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>
__attribute__((weak)) pid_t ub_flac_start(int fd, uint32_t peer) { (void)peer; close(fd); return -1; }
__attribute__((weak)) int ub_flac_command(int argc, char **argv) { (void)argc; (void)argv; return -1; }
__attribute__((weak)) int ub_premain_pair(int pid, unsigned long long born, const char *a, const char *b) {
 (void)pid; (void)born; (void)a; (void)b; return 0;
}
