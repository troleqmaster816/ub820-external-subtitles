#ifndef UB_ITEM_ROWS_H
#define UB_ITEM_ROWS_H
#include <sys/mman.h>
#include "features/subtitles/model/subtitle_ops.h"

/* A list's rows, kept for the life of the process. Mapped, so that empty rows cost neither memory nor payload. */
static inline struct ub_item *ub_item_rows(struct ub_item **rows) {
 if (!*rows) {
  void *p = mmap(0, UB_MAX_ITEMS * sizeof **rows, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p != MAP_FAILED) *rows = p;
 }
 return *rows;
}
#endif
