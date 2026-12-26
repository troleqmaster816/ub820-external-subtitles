/* apl_meda_bdplay's side of the life record (1.82 and 1.85, identical bytes): the ESL lifecycle hooks the manifest
 * installs (backend_hooks.json: ESL_Open 0x1cd94, ESL_Close 0x1cfc8, the session end 0x18a90), the stock bytes the
 * record reads and writes (the play-info seconds 0x4440c, the loaded byte 0x434e8, the Open thread's running byte
 * 0x4350d), the payload's name and the player's kind. The hooks never run controller code: each is the record's entry points in
 * order (life_record.c); the Open waits for the stock creator's mark first (O0), then admits and waits.
 * The ESL originals are never called but the session end's, at E2. */
#define _GNU_SOURCE
#include "features/subtitles/host/sub_host.h"
#pragma GCC visibility push(hidden)
#include "features/subtitles/host/lifecycle.h"
#pragma GCC visibility pop
/* the stock entries the manifest fills (backend_hooks.json) */
int (*ub_original_open)(const char *);
int (*ub_original_close)(void);
int (*ub_original_session_end)(int);
const struct ub_api ub_life_stock UB_BD_LOCAL={(volatile uint32_t *)0x4440c,(volatile unsigned char *)UB_BDPLAY_LOADED_VA,
                          (volatile unsigned char *)UB_BDPLAY_OPEN_RUNNING_VA};
const char ub_life_payload[] UB_BD_LOCAL="bdplay";
const uint32_t ub_host_kind UB_BD_LOCAL=UB_HOST_BDPLAY;
/* ESL_Open 0x1cd94 on the stock Open thread: 0 when an engine took the file, 3 when none did (lifecycle.h) */
int ub_hook_open(const char *path){struct ub_life_ticket t;ub_life_open_guard();if(ub_life_open_admit(path,&t))return 3;return ub_life_open_wait(&t);}
/* ESL_Close 0x1cfc8, nested in the session end while loaded: 0 always */
int ub_hook_close(void){return ub_life_close();}
/* the stock session end 0x18a90 (event 0xb234 notify 1, the process exit notify 0): the original runs at E2 */
int ub_hook_session_end(int notify){return ub_life_session_end(notify,ub_original_session_end);}
