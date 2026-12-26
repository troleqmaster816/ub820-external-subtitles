/* The stock scroll indicator for Helper lists (vscroll.h). Linked into the menu payload
 * (apl_dispsrv) and the settings payload (apl_setting); it uses only GTK and CTK exports both
 * programs import themselves (1.82 and 1.85). */
#include "platform/ui/vscroll.h"

typedef unsigned int GType;
extern void *CTK_vscrollbar_new(void *);
extern void *gtk_adjustment_new(float,float,float,float,float,float);
extern void *gtk_range_get_adjustment(void *);
extern void gtk_signal_emit_by_name(void *,const char *,...);
extern GType gtk_fixed_get_type(void);
extern void *gtk_type_check_object_cast(void *,GType);
extern void gtk_widget_set_name(void *,const char *),gtk_widget_show(void *),gtk_widget_hide(void *);
extern void gtk_widget_set_usize(void *,int,int),gtk_widget_set_uposition(void *,int,int);
extern void gtk_fixed_put(void *,void *,int,int);

/* GtkAdjustment's fields after its GtkObject header, as gtk_adjustment_new (libgtk 0x29997938,
 * 1.82; 1.85 code equal) stores them: lower +0x10, upper +0x14, value +0x18, step +0x1c, page
 * increment +0x20, page size +0x24. */
enum { ADJ_LOWER=4, ADJ_UPPER, ADJ_VALUE, ADJ_STEP, ADJ_PAGE_INC, ADJ_PAGE_SIZE, ADJ_FIELDS };

void *ui_vscroll_new(void *fixed,const char *name,int x,int y,int w,int h){
 void *adj,*sb;
 if(!fixed)return 0;
 adj=gtk_adjustment_new(0.0f,0.0f,1.0f,1.0f,1.0f,1.0f);if(!adj)return 0;
 sb=CTK_vscrollbar_new(adj);if(!sb)return 0;
 gtk_widget_set_name(sb,name);gtk_fixed_put(gtk_type_check_object_cast(fixed,gtk_fixed_get_type()),sb,x,y);
 gtk_widget_set_uposition(sb,x,y);gtk_widget_set_usize(sb,w,h);gtk_widget_hide(sb);
 return sb;
}

void ui_vscroll_set(void *sb,unsigned int first,unsigned int total,unsigned int view){
 float *a,want[ADJ_FIELDS];unsigned int i,same=1;
 if(!sb)return;
 if(total<=view){gtk_widget_hide(sb);return;}
 /* the adjustment CTK_vscrollbar_new watches: the range's own (+0x5c, gtk_range_get_adjustment
  * libgtk 0x299ce284; CTK_vscrollbar_new connects to the same field) */
 a=(float *)gtk_range_get_adjustment(sb);if(!a){gtk_widget_hide(sb);return;}
 want[ADJ_LOWER]=0.0f;want[ADJ_UPPER]=(float)total;want[ADJ_VALUE]=(float)first;want[ADJ_STEP]=1.0f;
 want[ADJ_PAGE_INC]=(float)view;want[ADJ_PAGE_SIZE]=(float)view;
 for(i=ADJ_LOWER;i<ADJ_FIELDS;i++)if(a[i]!=want[i]){a[i]=want[i];same=0;}
 /* one "changed" for the new values: libctk's arrow update and GtkRange's slider read them. GtkRange's own
  * handler (libgtk 0x299d24d8) moves value to lower only when the bounds changed but value did not and the
  * old page covered the range: only the first set after creation (0/1/1) can meet that, with first 0 */
 if(!same)gtk_signal_emit_by_name(a,"changed");
 gtk_widget_show(sb);
}
