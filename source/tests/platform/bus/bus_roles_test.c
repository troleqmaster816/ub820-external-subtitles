/* The players that serve bdplay.sock (platform/bus/bus.h UB_BUS_ROLES_SUBTITLE_HOST): apl_meda_dvdv's role is its
 * own executable, and a client that asks for a set of server roles links to whichever of them serves and names it
 * in its link event; a client that asks for one role still links to that role only. Host, ASan and UBSan. */
#include "tests/platform/bus/bus_fixture.h"
#define UB_CASE_TEST "bus_roles_test"
#define failures bus_test_failures
#include "tests/ub_test_case.h"
#undef CHECK
#define CHECK(expr) do { if (!(expr)) { \
 printf("FAIL " UB_CASE_TEST ": case %s: line %d: %s\n",ub_case_now,__LINE__,#expr); \
 failures++; if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

static int open_roles(struct fx_client *f, uint32_t server_role, uint32_t server_roles) {
 struct ub_bus_client_cfg cfg;
 memset(f, 0, sizeof *f); memset(&cfg, 0, sizeof cfg);
 cfg.service = UB_BUS_SVC_BDPLAY; cfg.role = UB_BUS_ROLE_DISPSRV;
 cfg.server_role = server_role; cfg.server_roles = server_roles; cfg.now = bus_now;
 if (ub_bus_client_open(&f->c, &cfg)) return -1;
 fx_register(&f->c); pump();
 return 0;
}
/* this process as a server of bdplay.sock with role `as`; the stock names point at it as `bdplay`/`dvdv` say */
static void serve_as(uint32_t as, int bdplay, int dvdv) {
 bus_stock_link("apl_meda_bdplay", bdplay ? 0 : "/dev/null");
 bus_stock_link("apl_meda_dvdv", dvdv ? 0 : "/dev/null");
 fx_reset(); fx_servers[0] = &fx_srv;
 CHECK(fx_open_as(&fx_srv, UB_BUS_SVC_BDPLAY, as) == 0);
}
static void serve_end(void) {
 ub_bus_server_close(&fx_srv); fx_servers[0] = 0;
 bus_stock_link("apl_meda_bdplay", 0); bus_stock_link("apl_meda_dvdv", "/dev/null");
}

/* the role's number, name and executable rule */
static void dvdv_role(void) {
 uint64_t birth;
 CHECK(UB_BUS_ROLE_DVDV == 8 && UB_BUS_ROLE_SFTP == 9 && UB_BUS_ROLE_LAST == UB_BUS_ROLE_SFTP);
 CHECK(!strcmp(ub_bus_role_name(UB_BUS_ROLE_DVDV), "dvdv") && !strcmp(ub_bus_role_name(UB_BUS_ROLE_BDV), "bdv"));
 CHECK(!strcmp(ub_bus_role_name(UB_BUS_ROLE_LAST + 1), "none"));
 CHECK(UB_BUS_ROLES_SUBTITLE_HOST == (UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_DVDV)));
 bus_stock_link("apl_meda_dvdv", "/dev/null");
 CHECK(!(ub_bus_pid_roles(getpid(), geteuid(), &birth) & UB_BUS_ROLE_BIT(UB_BUS_ROLE_DVDV)));
 bus_stock_link("apl_meda_dvdv", 0);
 CHECK(ub_bus_pid_roles(getpid(), geteuid(), &birth) & UB_BUS_ROLE_BIT(UB_BUS_ROLE_DVDV));
 CHECK(ub_bus_role_first(UB_BUS_ROLE_BIT(UB_BUS_ROLE_DVDV)) == UB_BUS_ROLE_DVDV);
 bus_stock_link("apl_meda_dvdv", "/dev/null");
}
/* a server of either player is linked by a client that asks for the set; its link event names the one */
static void set_links_either(void) {
 struct fx_client f;
 serve_as(UB_BUS_ROLE_DVDV, 0, 1);
 CHECK(open_roles(&f, UB_BUS_ROLE_BDPLAY, UB_BUS_ROLES_SUBTITLE_HOST) == 0);
 CHECK(f.link == UB_BUS_LINK_READY && f.server_role == UB_BUS_ROLE_DVDV);
 fx_client_close(&f); serve_end();
 serve_as(UB_BUS_ROLE_BDPLAY, 1, 0);
 CHECK(open_roles(&f, UB_BUS_ROLE_BDPLAY, UB_BUS_ROLES_SUBTITLE_HOST) == 0);
 CHECK(f.link == UB_BUS_LINK_READY && f.server_role == UB_BUS_ROLE_BDPLAY);
 fx_client_close(&f); serve_end();
}
/* a client that asks for one role never links to the other player, nor does a set without it */
static void single_role_stays(void) {
 struct fx_client f;
 serve_as(UB_BUS_ROLE_DVDV, 0, 1);
 CHECK(open_roles(&f, UB_BUS_ROLE_BDPLAY, 0) == 0);
 CHECK(f.link != UB_BUS_LINK_READY && !f.links);
 advance(10000);
 CHECK(f.link != UB_BUS_LINK_READY && !f.links);
 fx_client_close(&f);
 CHECK(open_roles(&f, UB_BUS_ROLE_BDPLAY, UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY)) == 0);
 CHECK(f.link != UB_BUS_LINK_READY && !f.links);
 fx_client_close(&f); serve_end();
}
/* the set must contain server_role and name only roles that exist */
static void set_cfg_checked(void) {
 struct fx_client f;
 CHECK(open_roles(&f, UB_BUS_ROLE_ENGAGE, UB_BUS_ROLES_SUBTITLE_HOST) == -1);
 CHECK(open_roles(&f, UB_BUS_ROLE_BDPLAY, UB_BUS_ROLES_SUBTITLE_HOST | UB_BUS_ROLE_BIT(UB_BUS_ROLE_LAST + 1)) == -1);
 CHECK(open_roles(&f, UB_BUS_ROLE_BDPLAY, UB_BUS_ROLES_SUBTITLE_HOST | 1u) == -1);
 CHECK(open_roles(&f, UB_BUS_ROLE_BDPLAY, UB_BUS_ROLES_SUBTITLE_HOST) == 0);
 fx_client_close(&f);
}

/* Only the intersection with the registered roles counts. No HELLO on
 * REPORT, so sender-supplied role arguments cannot disambiguate it. */
static unsigned seen_role;
static void take_report(struct ub_bus_call *c){
 seen_role=ub_bus_call_peer(c)->role;
 CHECK(!ub_bus_call_session(c));
}
static void report_roles(void){
 const struct ub_bus_op op={OP_REPORT,UB_BUS_K_REPORT,0,1,1,
  UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDV)|UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY),0};
 struct ub_bus_server_cfg cfg={.service=UB_BUS_SVC_ENGAGE,.role=UB_BUS_ROLE_ENGAGE,
  .sessions_max=1,.ops=&op,.op_count=1,.now=bus_now};
 fx_reset();fx_servers[0]=&fx_srv;handler=take_report;
 CHECK(!ub_bus_server_open(&fx_srv,&cfg));
 for(unsigned roles=0;roles<4;roles++){
  bus_stock_link("apl_bdv",roles&1?0:"/dev/null");
  bus_stock_link("apl_meda_bdplay",roles&2?0:"/dev/null");
  seen_role=0;
  CHECK(!ub_bus_report(UB_BUS_SVC_ENGAGE,UB_BUS_ROLE_MGR,UB_BUS_ROLE_ENGAGE,OP_REPORT,"x",1));
  pump();
  CHECK(seen_role==(roles==1?UB_BUS_ROLE_BDV:roles==2?UB_BUS_ROLE_BDPLAY:0));
 }
 CHECK(fx_calls==2);
 bus_stock_link("apl_bdv","/dev/null");serve_end();
}
int main(void) {
 bus_test_setup();
 (void)bus_test_case;   /* the fixture's CASE label: these cases are named by UB_CASE */
 UB_CASE(0, report_roles);
 UB_CASE(0, dvdv_role);
 UB_CASE(0, set_links_either);
 UB_CASE(0, single_role_stays);
 UB_CASE(0, set_cfg_checked);
 return ub_case_finish() || bus_test_end(UB_CASE_TEST, "the DVDV role, a client's set of server roles and its link event");
}
