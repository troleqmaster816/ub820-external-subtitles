/* The menu payload for tests that need no drawing: its sources as one translation unit
 * (menu_payload.h), the modal slot (slot_test.h), the SYSTEM topic feed (sys_feed.h), libmulang's
 * lookup and CTK/GTK stubs that create nothing (tests leave m.active 0 or check state, not
 * widgets). Include once, first. */
#ifndef UB_TEST_MENU_FIXTURE_H
#define UB_TEST_MENU_FIXTURE_H
#define _GNU_SOURCE
#ifndef UB_HOST_TEST
#error "menu fixtures require UB_HOST_TEST, including when run under QEMU"
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "tests/hosts/dispsrv/menu_payload.h"
#include "tests/hosts/dispsrv/slot_test.h"
#include "tests/hosts/dispsrv/sys_feed.h"
#include "tests/platform/ui/vscroll_fake.h"
#include "tests/hosts/dispsrv/dark_fake.h"
/* libmulang's lookup, which the menu payload imports (Subtitle Settings' External value) */
const char *gettext_ppro2(unsigned int id){return id==0xb03u?"On":id==0xb02u?"Off":"";}
/* These APIs are linked but not called: tests leave m.active=0, so render()
 * returns before entering CTK. Keep native signatures compiler-checked. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define VOID(name,args) void name args {}
#define TYPE(name) GType name(void){return 1;}
#define NEW(name) Widget name(void){return 0;}
NEW(CTK_window_new) NEW(CTK_fixed_new)
NEW(CTK_progressbar_new) TYPE(gtk_progress_get_type)
VOID(gtk_progress_configure,(Widget w,float value,float min,float max))
Widget CTK_label_new(const char *text){return 0;}
Widget CTK_stock_button_new(int style,const char *text){return 0;}
TYPE(CTK_window_get_type) TYPE(CTK_fixed_get_type) TYPE(CTK_imagebutton_get_type)
GType CTK_button_get_type(void){return DF_BUTTON;} GType gtk_container_get_type(void){return DF_CONTAINER;}   /* the dark walk's types */
TYPE(gtk_fixed_get_type) TYPE(gtk_label_get_type)
Widget gtk_type_check_object_cast(Widget w,GType type){return w;}
VOID(gtk_widget_set_name,(Widget w,const char *name))
void gtk_widget_show(Widget w){vs_visible(w,1);} void gtk_widget_hide(Widget w){vs_visible(w,0);}
VOID(gtk_widget_set_usize,(Widget w,int width,int height)) VOID(gtk_widget_set_uposition,(Widget w,int x,int y))
VOID(gtk_widget_set_state,(Widget w,int state)) VOID(gtk_widget_set_sensitive,(Widget w,int enabled)) VOID(gtk_widget_destroy,(Widget w))
VOID(gtk_container_add,(Widget w,Widget child)) VOID(gtk_fixed_put,(Widget w,Widget child,int x,int y))
VOID(gtk_label_set_text,(Widget w,const char *text)) VOID(gtk_label_set_justify,(Widget w,int alignment))
VOID(CTK_window_set_layer,(Widget w,int layer)) VOID(CTK_fixed_set_shape,(Widget w,int shape)) VOID(CTK_fixed_set_alpha,(Widget w,int alpha))
VOID(CTK_button_set_text,(Widget w,const char *text)) VOID(CTK_button_set_shape,(Widget w,int shape))
static char df_tile[4][96];
void CTK_imagebutton_set_bgpixmap(Widget w,int state,const char *path){
 if(state==4 && (uintptr_t)w-1<4)snprintf(df_tile[(uintptr_t)w-1],96,"%s",path);
}
/* the picker's native blocks: tabs, pixmaps, label alignment; the scroll indicator on vscroll_fake.h (its bars
 * are this fixture's own: a test that sets m.scroll sees what the viewer sees) */
Widget CTK_text_button_new(const char *text){return 0;}
Widget CTK_pixmap_new(int kind,const char *path){return 0;} TYPE(CTK_pixmap_get_type) VOID(CTK_pixmap_set,(Widget w,const char *path))
static char fixture_bars[VS_BARS];static unsigned fixture_bar_next;
Widget CTK_vscrollbar_new(void *adjustment){return vs_made(&fixture_bars[fixture_bar_next++%VS_BARS],adjustment);}
void *gtk_adjustment_new(float v,float lo,float hi,float step,float page,float size){return vs_adjustment(v,lo,hi,step,page,size);}
void gtk_adjustment_set_value(void *a,float v){(void)a;(void)v;}
VOID(gtk_fixed_move,(Widget w,Widget child,int x,int y))
TYPE(gtk_misc_get_type) VOID(gtk_misc_set_alignment,(Widget w,float x,float y))
unsigned int g_timeout_add(unsigned int interval,int (*fn)(void *),void *arg){return 1;}
unsigned int gtk_signal_connect(Widget w,const char *name,void (*fn)(Widget,void *),void *arg){return 1;}
#pragma GCC diagnostic pop
#endif
