/* The catalogue's mmap alone can be refused (refuse_rows). forget_rows gives an area back, so its first use can be tested again. */
#include <sys/mman.h>
static int refuse_rows;
#define mmap(...) (refuse_rows ? MAP_FAILED : mmap(__VA_ARGS__))
#include "features/subtitles/model/item_rows.h"
#undef mmap
static void forget_rows(struct ub_item **rows){
 if(*rows)assert(!munmap(*rows,UB_MAX_ITEMS*sizeof **rows));
 *rows=NULL;
}
