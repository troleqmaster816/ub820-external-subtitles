/* OPTIONS: Sound Settings as a row of Operation Menu, right under Soundtrack, while the External Audio
 * tile takes its place in the column (with Helper's modules; stock apl_dispsrv 1.82, and 1.85 by the
 * code-identity rule: every function, table and offset below is byte-identical in both).
 * Included by hosts/dispsrv/hooks.c after subtitle_panel.h (its row-state and page-builder hooks call
 * in here).
 *
 * The one rule (sound_on, decided once per root build, before stock's): the External Audio tile is
 * offered (audio_ui_offer) AND stock lists Operation Menu (0,-1) and Sound Settings (2,-1) as tiles (3)
 * AND Operation Menu has room for one more row. Where it is false the column and the pages are stock's.
 *
 * Stock's invariant kept: while a category page is open, the selected root descriptor (ctx+0x494) is
 * the one whose child is that page. 0x188e4c hides every page 1-4 that is not that child, so the sound
 * page (3) opened from an Operation Menu row would be hidden if the selection stayed on Operation Menu.
 *  - The tile: the row-state hook answers 0 for (2,-1), so 0x187d48 lists no Sound Settings tile.
 *  - The parked category: after stock's tiles and Helper's, one more root descriptor {id 2, state 0,
 *    child 3}, not counted (+0x6d4), so ▲▼ (0x194878 takes states 1 and 3 only) and the column never
 *    reach it; 0x187d48 clears all 15 at every build. Page 3 is built and hidden as 0x189d10 does for a
 *    listed category (0x189b44, 0x188e1c). The Sound Effect key (0x127) opens no page: stock shows its
 *    Sound Effects quick selector (0x194c90 sets ctx+0x33d0 to 6, 0x18a070 case 6, 0x18f85c(0x62),
 *    0x1a4704), after a presence check (0x193844 -> 0x193710(3,0x61): a built page 3 and a root slot
 *    whose child is 3), which keeps the inputs stock gives it.
 *  - The row: after 0x187f18 built page 1 (its only caller is 0x189b44; page 1 is built only by the open
 *    loop 0x189d10), the rows after Soundtrack (type 4) move down one descriptor and {id 2, kind 0,
 *    label 0x225808[2], state 3, child 3} goes in: exactly the descriptor 0x187f18 itself makes for type
 *    2 (kind 0 for types < 4, label from the table, child 0x2258f0[2] = 3). The label is read from the
 *    table, never a text id written here. Soundtrack masked out: first. Counts +0x6d8/+0x648 and the
 *    first selectable row +0x498 as 0x187f18 computes them.
 *  - OK on the row: the root selection becomes the parked index, then stock enters page 3 (0x194878:
 *    OK on a row with a child builds it and makes it current) and its refresh finds child 3 selected.
 *  - RETURN, or ◄ on any row but Analogue Volume (type 0x70, where stock's ◄ changes the value), on the
 *    sound page while the parked category is selected: the root selection becomes the Operation Menu tile
 *    and page 1's selection the row, both found by descriptor; stock takes the key (to the column), then
 *    the same event as OK (into Operation Menu, not rebuilt: 0x194878 enters a category page without
 *    0x189b44). The second RETURN goes to the column as stock does. Stock's router dispatches pages below
 *    0x10 straight to 0x194878 for these keys, so the two calls are two stock key actions.
 * No stock code keeps a page-1 row index across the insertion: 0x187f18 resets the selection itself;
 * 0x193588 (direct keys, Subtitle Settings' parent) finds rows by child; 0x18a6f4/0x18a63c speak the
 * current row's id; popups save the page word only (+0x574). Every index here is found by descriptor.
 * The root and page 1 are built in one 0x189d10 call on the UI thread. The availability check
 * relies on the row count staying consistent across both builds. If page 1 is full at insertion,
 * sr_insert leaves it unchanged. Sound Settings would then be inaccessible for that OPTIONS
 * session. The next root build checks again. */
#ifndef UB_SOUND_ROW_H
#define UB_SOUND_ROW_H
void (*ub_page_enter)(int);           /* 0x189b44: build page n's rows and panel */
void (*ub_page_hide)(int);            /* 0x188e1c: hide page n's panel */
const uint16_t *ub_row_text;          /* 0x225808: the row-type text ids */
const unsigned char *ub_page1_list;   /* 0x243730: Operation Menu's row types, 0xff-terminated */
extern unsigned int (*ub_original_row_state)(unsigned int,int,unsigned int,unsigned int);   /* subtitle_panel.h */
#define SR_SLOTS 15u                  /* descriptors per page and in the root */
#define SR_STRIDE 300u
#define SR_OPERATION 1u               /* Operation Menu's page */
#define SR_SOUND_PAGE 3u
#define SR_SOUND 2u                   /* Sound Settings' type (category 2) */
#define SR_SOUNDTRACK 4u
#define SR_ANALOGUE_VOLUME 0x70u
static struct descriptor *sr_rows(void *ctx,unsigned page){return (struct descriptor *)((char *)ctx+ROW_OFF+page*SR_STRIDE);}
static int sr_opener(const struct descriptor *d){return d->id==SR_SOUND&&d->child==(int32_t)SR_SOUND_PAGE&&d->state==3u;}
/* the parked category of this OPTIONS context, as written (0: none) */
static unsigned sr_park(void *ctx){
 const struct descriptor *d;
 if(!m.sound_park||!ctx||ctx!=m.ctx||m.sound_park>=SR_SLOTS)return 0;
 d=&sr_rows(ctx,0)[m.sound_park];
 return d->id==SR_SOUND&&d->state==0u&&d->child==(int32_t)SR_SOUND_PAGE?m.sound_park:0;
}
/* Operation Menu's rows as 0x187f18 will build them now: the types its states admit (1, 2, 3) */
static int sr_room(void){
 unsigned i,n=0;
 if(!ub_page1_list||!ub_original_row_state)return 0;
 for(i=0;i<64u&&ub_page1_list[i]!=0xffu;i++){unsigned s=ub_original_row_state(ub_page1_list[i],(int)SR_OPERATION,0,0);n+=s>=1u&&s<=3u;}
 return i<64u&&n<SR_SLOTS;
}
/* Before stock's root build: the one rule (not while the overlay manager is busy: the root hook then
 * leaves the build to stock alone). */
void sound_row_decide(void *ctx){
 m.sound_park=0;
 m.sound_on=ctx&&!ub_ov_busy(&ovm)&&ub_page_enter&&ub_page_hide&&ub_row_text&&ub_original_row_state&&audio_ui_offer(ctx)&&
            ub_original_row_state(0,-1,0,0)==3u&&ub_original_row_state(SR_SOUND,-1,0,0)==3u&&sr_room();
}
static int sr_hidden(unsigned type,int page){return m.sound_on&&page==-1&&type==SR_SOUND;}
/* After the root build (Helper's tiles appended): park the category after them, build and hide page 3. */
void sound_row_park(void *ctx){
 unsigned n;struct descriptor *root;
 if(!m.sound_on||!ctx||ctx!=m.ctx||!m.owner)return;
 n=*field(ctx,COUNT_OFF);root=sr_rows(ctx,0);
 if(n>=SR_SLOTS)return;
 if(m.sound_park==n&&sr_park(ctx))return;   /* a nested build parked it already */
 root[n]=(struct descriptor){SR_SOUND,0,0,0,(int32_t)SR_SOUND_PAGE};
 m.sound_park=n;
 ub_page_enter((int)SR_SOUND_PAGE);ub_page_hide((int)SR_SOUND_PAGE);
}
/* After 0x187f18 built page 1: the row right under Soundtrack. */
static unsigned sr_insert(void *ctx,int page,unsigned n){
 struct descriptor *r;unsigned at,i,first=0xffu;
 if(page!=(int)SR_OPERATION||!sr_park(ctx)||n>=SR_SLOTS)return n;
 r=sr_rows(ctx,SR_OPERATION);
 for(at=0;at<n&&r[at].id!=SR_SOUNDTRACK;at++){}
 at=at<n?at+1:0;
 memmove(&r[at+1],&r[at],(n-at)*sizeof *r);
 r[at]=(struct descriptor){SR_SOUND,0,ub_row_text[SR_SOUND],3,(int32_t)SR_SOUND_PAGE};
 n++;
 for(i=n;i<SR_SLOTS;i++)r[i].state=0;   /* ▲▼ scans all 15 */
 for(i=0;i<n&&first==0xffu;i++)if((r[i].state&~2u)==1u)first=i;
 *field(ctx,COUNT_OFF+4u*SR_OPERATION)=n;*field(ctx,ENABLED_OFF+4u*SR_OPERATION)+=1u;*field(ctx,SELECT_OFF+4u*SR_OPERATION)=first;
 return n;
}
/* RETURN, or ◄ on any row but Analogue Volume, on the sound page with the parked category selected: the root
 * selection becomes the Operation Menu tile and page 1's selection the row, both by descriptor; the tile's index, or
 * -1 when the key is not that. Every path that hands stock such a key calls it first: stock's refresh on page 0
 * reads the tile name 0x242d50[selection] (0x188e4c case 0), a table of six names whose [6] is 0xb02, not a name
 * (1.82 and 1.85), and the parked index is 6 on a 3D disc's six-tile column. */
static int sr_back(void *ctx,unsigned key){
 unsigned park=sr_park(ctx),page,row,count,i,om;struct descriptor *root,*r;
 if(!park)return -1;
 page=*field(ctx,PAGE_OFF);
 if(page!=SR_SOUND_PAGE||*field(ctx,SELECT_OFF)!=park)return -1;
 row=*field(ctx,SELECT_OFF+4u*page);
 if(key!=KEY_BACK&&!(key==KEY_LEFT&&!(row<SR_SLOTS&&sr_rows(ctx,SR_SOUND_PAGE)[row].id==SR_ANALOGUE_VOLUME)))return -1;
 root=sr_rows(ctx,0);count=*field(ctx,COUNT_OFF);
 for(om=0;om<count&&om<SR_SLOTS&&!(root[om].child==(int32_t)SR_OPERATION&&root[om].state==3u);om++){}
 if(om>=count||om>=SR_SLOTS)om=0;   /* never left on the parked entry */
 *field(ctx,SELECT_OFF)=om;
 r=sr_rows(ctx,SR_OPERATION);count=*field(ctx,COUNT_OFF+4u*SR_OPERATION);
 for(i=0;i<count&&i<SR_SLOTS&&!sr_opener(&r[i]);i++){}
 if(i<count&&i<SR_SLOTS)*field(ctx,SELECT_OFF+4u*SR_OPERATION)=i;
 return (int)om;
}
/* The router's keys for the row and the sound page; -1: not ours (the router goes on as usual). */
static int sr_key(void *ctx,unsigned key){
 unsigned park=sr_park(ctx),page,row;int om,rc;uint32_t *slot;
 if(!park||!ub_original_key_router)return -1;
 page=*field(ctx,PAGE_OFF);
 if(page>=SR_SLOTS)return -1;
 row=*field(ctx,SELECT_OFF+4u*page);
 if(page==SR_OPERATION){
  if(key==KEY_OK&&row<SR_SLOTS&&sr_opener(&sr_rows(ctx,SR_OPERATION)[row]))*field(ctx,SELECT_OFF)=park;
  return -1;
 }
 if((om=sr_back(ctx,key))<0)return -1;
 rc=ub_original_key_router();   /* stock: to the column */
 slot=event_key_slot();
 if(slot&&sr_rows(ctx,0)[om].child==(int32_t)SR_OPERATION&&*field(ctx,PAGE_OFF)==0){
  uint32_t was=*slot;
  *slot=KEY_OK;rc=ub_original_key_router();*slot=was;   /* stock: into Operation Menu */
 }
 return rc;
}
#endif
