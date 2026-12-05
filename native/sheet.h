#ifndef LOTUS_SHEET_H
#define LOTUS_SHEET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_SHEETS      26
#define MAX_COLS        256
#define MAX_ROWS        8192
#define CELL_HASH_SIZE  8192
#define MAX_NAMED_RANGES 256
#define MAX_RAW_LEN     512
#define MAX_STR_LEN     256

typedef struct {
    int sheet; /* 0..25 (A..Z) */
    int col;   /* 0..255 (A..IV) */
    int row;   /* 0..8191 (1..8192) */
} CellAddr;

typedef struct {
    CellAddr start;
    CellAddr end;
} CellRange;

typedef enum {
    CELL_EMPTY = 0,
    CELL_NUMBER,
    CELL_LABEL,
    CELL_FORMULA
} CellType;

typedef enum {
    VAL_EMPTY = 0,
    VAL_NUM,
    VAL_STR,
    VAL_ERR,
    VAL_NA
} ValType;

typedef struct {
    ValType type;
    double num;
    char str[MAX_STR_LEN];
} Value;

typedef enum {
    FMT_DEFAULT = 0,
    FMT_GENERAL,
    FMT_FIXED,
    FMT_SCI,
    FMT_CURRENCY,
    FMT_COMMA,
    FMT_PERCENT,
    FMT_PLUSMINUS,
    FMT_DATE_LONG,   /* DD-MMM-YY */
    FMT_DATE_SHORT,  /* DD-MMM */
    FMT_DATE_MONTH,  /* MMM-YY */
    FMT_TIME,        /* HH:MM AM/PM */
    FMT_TEXT,        /* Show formula text */
    FMT_HIDDEN
} CellFormat;

typedef struct Cell {
    CellAddr addr;
    CellType type;
    char raw[MAX_RAW_LEN];
    Value val;
    CellFormat fmt;
    uint8_t decimals;
    uint8_t eval_state; /* 0=unvisited, 1=visiting, 2=done */
    struct Cell *next;
} Cell;

typedef struct {
    char name[32];
    CellRange range;
} NamedRange;

typedef enum {
    GRAPH_LINE = 0,
    GRAPH_BAR,
    GRAPH_XY,
    GRAPH_STACK_BAR,
    GRAPH_PIE
} GraphType;

typedef struct {
    GraphType type;
    bool has_x;
    CellRange x_range;
    bool has_series[6];
    CellRange series[6];
    char legend[6][32];
    char title1[80];
    char title2[80];
    char x_title[64];
    char y_title[64];
    bool grid_h;
    bool grid_v;
    bool split_window;
} GraphSettings;

typedef struct UndoEntry {
    CellAddr addr;
    CellType type;
    char raw[MAX_RAW_LEN];
    CellFormat fmt;
    uint8_t decimals;
} UndoEntry;

typedef struct UndoSnapshot {
    UndoEntry *entries;
    size_t count;
    int sheet_count;
    int default_col_width;
    struct UndoSnapshot *prev;
} UndoSnapshot;

typedef struct Workbook {
    Cell *buckets[CELL_HASH_SIZE];
    size_t cell_count;
    int sheet_count;
    int col_width[MAX_SHEETS][MAX_COLS];
    bool col_hidden[MAX_SHEETS][MAX_COLS];
    int default_col_width;
    CellFormat global_fmt;
    uint8_t global_decimals;
    char default_label_prefix;
    bool auto_recalc;
    bool has_circ;
    bool dirty;
    bool needs_recalc;
    char filename[512];
    NamedRange names[MAX_NAMED_RANGES];
    int name_count;
    GraphSettings graph;
    UndoSnapshot *undo_top;
    int undo_depth;
} Workbook;

/* Lifecycle */
Workbook *wb_create(void);
void wb_destroy(Workbook *wb);
void wb_clear(Workbook *wb);

/* Coordinate utilities */
void col_to_name(int col, char *buf, size_t sz);
int name_to_col(const char *s, size_t *consumed);
void addr_to_str(CellAddr a, bool include_sheet, char *buf, size_t sz);
bool parse_addr(const char *s, int default_sheet, CellAddr *out, size_t *consumed);
bool parse_range(Workbook *wb, const char *s, int default_sheet, CellRange *out);
void normalize_range(CellRange *r);

/* Cell access & editing */
Cell *wb_get_cell(const Workbook *wb, CellAddr addr);
Cell *wb_ensure_cell(Workbook *wb, CellAddr addr);
void wb_delete_cell(Workbook *wb, CellAddr addr);
void wb_set_input(Workbook *wb, CellAddr addr, const char *input);
void wb_set_number(Workbook *wb, CellAddr addr, double num);
void wb_set_label(Workbook *wb, CellAddr addr, char prefix, const char *text);
void wb_set_formula(Workbook *wb, CellAddr addr, const char *expr);
void wb_set_cell_format(Workbook *wb, CellAddr addr, CellFormat fmt, uint8_t decimals);

/* Formatting & layout */
int wb_get_col_width(const Workbook *wb, int sheet, int col);
void wb_set_col_width(Workbook *wb, int sheet, int col, int width);
void wb_format_cell(const Workbook *wb, const Cell *c, int width, char *out, size_t out_sz);
void wb_format_number(double v, CellFormat fmt, uint8_t decimals, int width, char *out, size_t out_sz);
const char *format_name_short(CellFormat fmt, uint8_t decimals, char *buf, size_t sz);

/* Lotus serial dates (1 = Jan 1, 1900; Lotus 1900 leap-year bug compatible) */
double lotus_date_serial(int year, int month, int day);
void lotus_serial_to_ymd(int serial, int *year, int *month, int *day);
int lotus_today_serial(void);

/* Range & worksheet operations */
void wb_erase_range(Workbook *wb, CellRange r);
void wb_format_range(Workbook *wb, CellRange r, CellFormat fmt, uint8_t decimals);
void wb_label_prefix_range(Workbook *wb, CellRange r, char prefix);
void wb_copy_range(Workbook *wb, CellRange src, CellAddr dst);
void wb_move_range(Workbook *wb, CellRange src, CellAddr dst);
void wb_value_range(Workbook *wb, CellRange src, CellAddr dst);
void wb_transpose_range(Workbook *wb, CellRange src, CellAddr dst);
void wb_fill_range(Workbook *wb, CellRange r, double start, double step, double stop);
void wb_sort_range(Workbook *wb, CellRange r, int key_col, bool ascending);
void wb_insert_row(Workbook *wb, int sheet, int row);
void wb_delete_row(Workbook *wb, int sheet, int row);
void wb_insert_col(Workbook *wb, int sheet, int col);
void wb_delete_col(Workbook *wb, int sheet, int col);
void wb_insert_sheet(Workbook *wb, int sheet);
void wb_delete_sheet(Workbook *wb, int sheet);

/* Named ranges */
bool wb_set_name(Workbook *wb, const char *name, CellRange r);
bool wb_delete_name(Workbook *wb, const char *name);
const NamedRange *wb_find_name(const Workbook *wb, const char *name);

/* Undo */
void wb_push_undo(Workbook *wb);
bool wb_undo(Workbook *wb);

/* Formula rewriting for Copy/Move/Insert/Delete */
void rewrite_formula_refs(const char *src, char *dst, size_t dst_sz,
                          int dsheet, int dcol, int drow);

/* Recalculation (implemented in formula.c) */
void wb_recalc(Workbook *wb);

/* Value helpers */
static inline Value val_empty(void) { Value v = {VAL_EMPTY, 0.0, ""}; return v; }
static inline Value val_num(double x) { Value v = {VAL_NUM, x, ""}; return v; }
static inline Value val_err(void) { Value v = {VAL_ERR, 0.0, "ERR"}; return v; }
static inline Value val_na(void) { Value v = {VAL_NA, 0.0, "NA"}; return v; }
Value val_str(const char *s);

#endif
