#ifndef UB_DISC_TITLE_H
#define UB_DISC_TITLE_H
#include <stddef.h>

/* The mounted disc's film title, or 0. Blu-ray bdmt_*.xml metadata is preferred;
 * otherwise the ISO 9660/Joliet or UDF volume label is read from the mounted
 * device. The result is trimmed and NUL-terminated. */
int ub_disc_title(const char *root, char *out, size_t size);

/* The first non-empty <di:name> in a bounded Blu-ray metadata XML document.
 * Decodes predefined and numeric XML entities. 0 on success; out is unchanged
 * on failure. */
int ub_bd_metadata_title(const char *xml, size_t len, char *out, size_t size);

/* One 2048-byte sector. ISO 9660 primary/supplementary descriptor, or UDF
 * Logical Volume Descriptor (tag identifier 6). 0 and out untouched on failure. */
int ub_iso_volume_label(const unsigned char *sector, char *out, size_t size);
int ub_udf_volume_label(const unsigned char *sector, char *out, size_t size);

#endif