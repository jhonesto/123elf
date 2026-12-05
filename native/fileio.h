#ifndef LOTUS_FILEIO_H
#define LOTUS_FILEIO_H

#include "sheet.h"
#include <stdbool.h>

/* Load .WK3, .WK1, or .CSV (auto-detected by magic header or extension) */
bool fileio_load(Workbook *wb, const char *path, char *err_buf, size_t err_sz);

/* Save .WK3, .WK1, or .CSV (selected by extension; defaults to .wk3) */
bool fileio_save(Workbook *wb, const char *path, char *err_buf, size_t err_sz);

/* Export a range (or entire active sheet) as formatted plain text (/Print File) */
bool fileio_print_text(Workbook *wb, int sheet, const char *path, char *err_buf, size_t err_sz);

/* Import CSV into current workbook starting at cursor */
bool fileio_import_csv(Workbook *wb, CellAddr origin, const char *path, char *err_buf, size_t err_sz);

/* Low-level helpers exposed for unit testing */
double decode_x87_80(const uint8_t b[10], bool *is_err, bool *is_na);
void   encode_x87_80(double v, uint8_t b[10]);
double decode_wk3_smallnum(uint16_t raw);

#endif
