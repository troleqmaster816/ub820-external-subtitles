/* Verify the overlay manager's button policy (CL0) from engage's SYSTEM topic
 * against the expected bits in markers() (hosts/dispsrv/hooks.c, ub_button_policy).
 * The remote payload enables the Netflix and INTERNET choices and digit shortcuts.
 * External Subtitles supplies its own flag independently.
 * Exercise all 48 combinations of payload availability, Netflix and INTERNET
 * choices, subtitle availability and shortcuts. The policy starts at zero
 * and keeps its last snapshot when the link goes down. */
#include "tests/hosts/dispsrv/menu_fixture.h"

static uint32_t markers(int keys, int netflix, int internet, int extsub) {
 uint32_t p = 0;
 if (keys && netflix == UB_SYS_NETFLIX_HELPER) p |= UB_KEY_NETFLIX_HELPER;
 if (keys && netflix == UB_SYS_NETFLIX_NOTHING) p |= UB_KEY_NETFLIX_OFF;
 if (keys && internet == UB_SYS_INTERNET_SUBTITLES) p |= UB_KEY_INTERNET_SUBS;
 if (extsub) p |= UB_KEY_EXTSUB_ENABLED;
 return p;
}
#define UB_CASE_TEST "button_policy_test"
#include "tests/ub_test_case.h"
static void policy_matrix(void) {
 static const int netflix[] = {UB_SYS_NETFLIX_STOCK, UB_SYS_NETFLIX_NOTHING, UB_SYS_NETFLIX_HELPER};
 static const int internet[] = {UB_SYS_INTERNET_STOCK, UB_SYS_INTERNET_SUBTITLES};
 unsigned cases = 0;
 int32_t v[UB_SYS_O_LAST + 1];
 assert(!hl.model.have_sys && ub_button_policy(&hl.model) == 0);
 for (int keys = 0; keys < 2; keys++)
  for (unsigned n = 0; n < 3; n++)
   for (unsigned i = 0; i < 2; i++)
    for (int extsub = 0; extsub < 2; extsub++) {
     for (unsigned k = 0; k <= UB_SYS_O_LAST; k++) v[k] = -1;
     v[UB_SYS_O_NETFLIX_KEY] = netflix[n] - UB_SYS_NETFLIX_STOCK; v[UB_SYS_O_INTERNET_KEY] = internet[i] - UB_SYS_INTERNET_STOCK;
     for (int alt = 0; alt < 2; alt++) {
      sys_feed_init((alt ? UB_SYS_F_ALT_DIGITS : 0u) | (keys ? UB_SYS_F_REMOTE_KEYS : 0u) | (extsub ? UB_SYS_F_EXTSUB : 0u), UB_SYS_LOG_MENU, v);
      sys_feed_send();
      assert(ub_button_policy(&hl.model) == (markers(keys, netflix[n], internet[i], extsub) | (keys && alt ? 16u : 0u)));
      cases++;
     }
    }
 /* the link down: the last snapshot's policy stays */
 helper_model_link(&hl.model, 0);
 assert(ub_button_policy(&hl.model) == (markers(1, UB_SYS_NETFLIX_HELPER, UB_SYS_INTERNET_SUBTITLES, 1) | UB_KEY_ALT_DIGITS));
 assert(cases == 48);
}
int main(void) {
 int failures=0;
 UB_CASE(0,policy_matrix);
 if(ub_case_finish())return 1;
 printf("button_policy_test passed (48 combinations, before a snapshot, link down)\n");
 return failures!=0;
}
