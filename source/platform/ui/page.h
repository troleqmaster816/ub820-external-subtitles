/* The Helper pages of apl_dispsrv, as the views that draw into them reach them: one child
 * window, inside stock OPTIONS or as an overlay of the modal slot, showing External Subtitles
 * (features/subtitles/ui/picker.c), UB820 Helper (hosts/dispsrv/helper_page.c) or
 * External Audio (hosts/dispsrv/audio_page.c). The host owns the window, its state
 * and the dispatch between page kinds (hosts/dispsrv/options_page.c).
 * With Helper's modules, apl_dispsrv's UI thread only. A feature includes this, never a host
 * header. */
#ifndef UB_UI_PAGE_H
#define UB_UI_PAGE_H
#include <stdint.h>
#include "platform/ui/ctk.h"
#include "platform/ui/helper_link.h"
#include "platform/ui/vscroll.h"

/* The page window (x 153, y 37, 650x480) on the native black panel. Rows are 34 apart (the
 * stock list's pitch), 30 high: 10 on the picker, from y 44 under the header; on the Helper
 * page from y 66 under its info line. */
#define PAGE_X 153
#define PAGE_Y 37
#define PAGE_W 650
#define PAGE_H 480
#define ROW_X 16
#define ROW_W 600
#define ROW_H 30
#define ROW_STRIDE 34
#define SUBS_ROW_Y 44
#define HELPER_ROW_Y 66
#define VIEW_ROWS 10u
/* The window's one scroll indicator (vscroll.h), right of the rows, as high as VIEW_ROWS rows. */
#define PAGE_SCROLL_X 624
#define PAGE_SCROLL_W 12
#define PAGE_SCROLL_H ((int)VIEW_ROWS*ROW_STRIDE-(ROW_STRIDE-ROW_H))
#define DROP_ROWS 11u
#define MAX_CUSTOM 3u      /* our root categories in OPTIONS */
#define LOG_LINES 160u     /* the Helper log view */
enum { PAGE_SUBS, PAGE_HELPER, PAGE_AUDIO };
enum { DROP_NONE, DROP_SUBS, DROP_REGION, DROP_NETFLIX, DROP_DVD, DROP_POWER, DROP_CPU, DROP_BRIGHTNESS, DROP_PAL, DROP_UOP, DROP_SFTP, DROP_DARK, DROP_KINDS };   /* DROP_KINDS: the count */
/* What a key did on the open page (OPTIONS or overlay). */
enum { PK_DONE, PK_CLOSE, PK_EXIT, PK_OTHER, PK_ROOM, PK_SYNC, PK_CODE };   /* ROOM, SYNC, CODE: a window replaces the page */

#include "platform/bus/audio.h"
/* The External Audio page (hosts/dispsrv/audio_page.c): the engine's topic as last read,
 * the page's own pick and SET, its view, dialog and the bar's draft. */
struct ui_audio {
 struct ub_ai_topic state;
 char path[UB_AI_PATH_MAX+1],memory[UB_AI_PATH_MAX+1],failed[UB_AI_PATH_MAX+1];
 struct ub_ai_scope sent,own,listing;
 uint32_t ticket,server,epoch,revision;
 unsigned action,known,dirty,flat,listed,leave,dialog,choice,top,shown,view,row,bar,items,list_row,press_key,go_now;
 uint32_t cancelled;   /* the own pick's revision whose CANCEL went (once) */
 struct ub_ai_scope fixed;    /* the revision an edit from this page made PCM the choice in, for its status line */
 struct ub_ai_scope played;   /* the revision last seen playing ours, or whose wait was told (rev 0: none), for the notice */
 unsigned obsolete;
 uint64_t press_ms,wait_ms;   /* wait_ms: when the shown wait for a file's index began, 0: none */
 int32_t draft;
 uint8_t pending[12],rate[4],fixing;
 uint32_t told;             /* the revision whose wait had its notice */
 char item[4][64];
 char list_error[128];
 const char *error,*what,*note;   /* note: an unexpected stop's line, until the tick offers it */
 Widget question,button[6],say,barw,bar_value,bar_fill,bar_text,bar_apply,notice;
};
struct menu_state {
 struct ui_audio audio;
 /* Sound Settings as Operation Menu's row (hosts/dispsrv/sound_row.h): this root build hides its tile;
  * the parked category's root index (0: none) */
 unsigned int sound_on,sound_park;
 void *ctx; Widget owner,window,fixed,title,info,footer,rows[VIEW_ROWS],list,list_fixed,drop[DROP_ROWS];
 Widget crumb,counter,tab[2],tabframe[5],check,check_label,keypix[4],keytext[4];
 Widget dirrows[VIEW_ROWS],uparrow;  /* folder rows (FOLDER_ROW_STYLE); Left-to-parent arrow */
 /* the scroll indicator of every page kind and the log view: made with the window (options_page.c),
  * set by each render of a list (ui_vscroll_set), hidden while the list fits */
 Widget scroll;
 int tiled[MAX_CUSTOM];
 unsigned int base,count,kinds[MAX_CUSTOM],kind;  /* our root categories: base..base+count-1 */
 /* pending: a listing of the page's runs on the link (pending_op: UB_SUB_Q_LIST or UB_SUB_Q_LIST_FLAT); epoch: the
  * playback the page's state is of (STATUS play_gen); server: the engine incarnation (sub_link_server) */
 unsigned int selected,first,timer,pending,pending_op,epoch,needs_list,refresh_guard;
 uint32_t server;
 /* the picker's SELECT: its ticket until its outcome, its deadline, the engine it went to, and "Preparing" shown */
 unsigned int sel_id,sel_deadline,sel_server,sel_preparing;
 /* the viewer's On / Off: never lost. Queued (the latest wins) until sent, one out at a time; sent, kept until its
  * answer, and queued again when it was not done for a passing reason (I/O); for the engine and playback it was
  * asked under */
 unsigned int display_queued,display_sent,display_sent_op,display_tries,display_server,display_epoch;
 uint32_t recover_seen;      /* the failed session whose notice was shown */
 uint32_t media_kind,media_number,deck_mode;
 int active; char notice[128];
 int log_view; unsigned int log_first,log_count; char *log_lines[LOG_LINES];
 int sftp_view; unsigned int sftp_sel;   /* the Helper page's SFTP view (helper_page.c) and its focused row */
 unsigned int drop_kind,drop_sel,drop_count;
 int overlay;               /* the open page is the overlay, not OPTIONS */
 int preview;               /* shown for the focused tile, not entered yet */
 unsigned int ticks;
 uint32_t ov_gen;           /* the overlay's generation in the modal slot */
 int hidden;                /* page hidden behind the brightness window */
 int moved;                 /* the focus was moved since the list was read */
 int flat_unsupported;      /* the engine refused LIST_FLAT (an older one) */
 int extsub;                /* External Subtitles is enabled */
 int header;                /* the focus is in the picker's header ... */
 unsigned int hsel;         /* ... on HDR_TAB_ALL, HDR_TAB_FOLDERS or HDR_CHECK */
 const char *check_png;     /* checkbox image now shown */
 Widget vbox[VIEW_ROWS],vlabel[VIEW_ROWS];  /* Helper rows' native value boxes */
 Widget sftp_name[3],sftp_note;             /* the SFTP view's login rows' names and its problem line */
 /* Picker choices (the SYSTEM options PICKER_VIEW and PICKER_FOLDERS), kept between openings
  * (m is never cleared); engage saves them on the stick. */
 unsigned int view;         /* VIEW_FOLDERS (default) or VIEW_ALL */
 int files_first;           /* Folders view: files above the folders */
 uint16_t picker_said;      /* the picker option changed last on the page (its row says how it went) */
 unsigned int close_seq;    /* overlay: close when this ticket succeeds */
 unsigned int auto_epoch;   /* engine generation listed automatically */
 uint32_t failed_rev;       /* listing the picker could not copy on this server */
 uint32_t auto_server;      /* and the engine incarnation (a replacement may reuse the generation) */
 char came_from[256];            /* folder left with Left: focused in its parent (a USB path with its NUL) */
};

#pragma GCC visibility push(hidden)
/* The pages' one state (hosts/dispsrv/options_page.c) and the process's one link to engage
 * (hosts/dispsrv/hooks.c; the Helper page's rows, the picker's choices, the room's look). */
extern struct menu_state m;
extern struct helper_link hl;

/* The window (hosts/dispsrv/options_page.c). */
void render(void);                       /* the open page as it is now (nothing without a window) */
void close_list(void);                   /* the value list or the brightness window goes */
void drop_page_widgets(void);            /* the page's widgets go; the slot is never asked */
void close_options_page(int restore);    /* a page inside stock OPTIONS closes (never the overlay) */
void scroll_rows(unsigned int total);    /* the selection inside the shown rows */

/* What apl_dispsrv answers its views (hosts/dispsrv). */
int options_shown(void);                 /* stock OPTIONS is up */
int options_sync_seconds(int32_t *s);    /* the player's own Synchronization seconds; -1 no OPTIONS context */
#pragma GCC visibility pop
#endif
