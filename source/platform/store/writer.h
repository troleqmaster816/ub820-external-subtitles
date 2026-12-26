/* The single-threaded stick programs (tools/ufs, tools/sftp) each own one transfer context. */
#ifndef UB_USB_WRITER_H
#define UB_USB_WRITER_H
#include <stdint.h>
struct ub_block_io { int failed; uint8_t bytes[131072] __attribute__((aligned(4096))); };
struct ub_block_io *ub_writer_io(void);
enum ub_compat { UB_INDETERMINATE = -1, UB_UNSUPPORTED, UB_APPLIED };
#if defined(UB_HOST_TEST) || defined(UB_SFTP_TEST)
static inline int ub_writer_prepare(void) { return UB_APPLIED; }
#else
int ub_writer_prepare(void);
#endif
/* Capture the entire call, including any retry made inside the provider. */
/* A successful native open transfers a handle even if an internal transfer
 * failed. Retire it once before propagating that earlier error. */
#define UB_ACQUIRE(call,release) __extension__ ({ \
 int ub_native; int ub_error=UB_TRANSFER((ub_native=(call))); \
 if (!ub_native && ub_error) { (void)(release); } \
 ub_error; })
#define UB_TRANSFER(call) (ub_writer_io()->failed = 0, ub_transfer_result((call)))
static inline int ub_transfer_result(int rc) { return ub_writer_io()->failed ? (int)0xffffd7bdu : rc; }
static inline int ub_rename_refused(int rc) { return rc == (int)0xffffd75fu || rc == (int)0xffffd7beu; }
#endif
