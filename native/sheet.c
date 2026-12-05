#include "sheet.h"
#include "formula.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static uint32_t addr_hash(CellAddr a) {
    uint32_t h = (uint32_t)a.sheet * 2654435761u ^
                 (uint32_t)a.col   * 2246822519u ^
                 (uint32_t)a.row   * 3266489917u;
    return h % CELL_HASH_SIZE;
}

static bool addr_eq(CellAddr a, CellAddr b) {
    return a.sheet == b.sheet && a.col == b.col && a.row == b.row;
}

static bool addr_valid(CellAddr a) {
    return a.sheet >= 0 && a.sheet < MAX_SHEETS &&
           a.col   >= 0 && a.col   < MAX_COLS   &&
           a.row   >= 0 && a.row   < MAX_ROWS;
}

Value val_str(const char *s) {
    Value v;
    v.type = VAL_STR;
    v.num = 0.0;
    if (s) {
        snprintf(v.str, sizeof(v.str), "%s", s);
    } else {
        v.str[0] = '\0';
    }
    return v;
}

static void free_undo_stack(Workbook *wb) {
    UndoSnapshot *u = wb->undo_top;
    while (u) {
        UndoSnapshot *prev = u->prev;
        free(u->entries);
        free(u);
        u = prev;
    }
    wb->undo_top = NULL;
    wb->undo_depth = 0;
}

static void init_defaults(Workbook *wb) {
    wb->sheet_count = 1;
    wb->default_col_width = 9;
    wb->global_fmt = FMT_GENERAL;
    wb->global_decimals = 2;
    wb->default_label_prefix = '\'';
    wb->auto_recalc = true;
    wb->has_circ = false;
    wb->dirty = false;
    wb->needs_recalc = false;
    wb->filename[0] = '\0';
    wb->name_count = 0;
    memset(wb->col_width, 0, sizeof(wb->col_width));
    memset(wb->col_hidden, 0, sizeof(wb->col_hidden));
    memset(&wb->graph, 0, sizeof(wb->graph));
    wb->graph.type = GRAPH_LINE;
    wb->graph.grid_h = true;
}

Workbook *wb_create(void) {
    Workbook *wb = calloc(1, sizeof(Workbook));
    if (!wb) return NULL;
    init_defaults(wb);
    return wb;
}

void wb_clear(Workbook *wb) {
    if (!wb) return;
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        Cell *c = wb->buckets[i];
        while (c) {
            Cell *next = c->next;
            free(c);
            c = next;
        }
        wb->buckets[i] = NULL;
    }
    wb->cell_count = 0;
    free_undo_stack(wb);
    init_defaults(wb);
}

void wb_destroy(Workbook *wb) {
    if (!wb) return;
    wb_clear(wb);
    free(wb);
}

/* ---- Coordinates ---- */

void col_to_name(int col, char *buf, size_t sz) {
    if (col < 0 || col >= MAX_COLS || sz < 3) {
        if (sz > 0) buf[0] = '\0';
        return;
    }
    if (col < 26) {
        buf[0] = (char)('A' + col);
        buf[1] = '\0';
    } else {
        buf[0] = (char)('A' + (col / 26) - 1);
        buf[1] = (char)('A' + (col % 26));
        buf[2] = '\0';
    }
}

int name_to_col(const char *s, size_t *consumed) {
    if (!s || !isalpha((unsigned char)s[0])) return -1;
    int c0 = toupper((unsigned char)s[0]) - 'A';
    if (isalpha((unsigned char)s[1])) {
        int c1 = toupper((unsigned char)s[1]) - 'A';
        int col = (c0 + 1) * 26 + c1;
        if (col < MAX_COLS && !isalpha((unsigned char)s[2])) {
            if (consumed) *consumed = 2;
            return col;
        }
        return -1;
    }
    if (consumed) *consumed = 1;
    return c0;
}

void addr_to_str(CellAddr a, bool include_sheet, char *buf, size_t sz) {
    char col[4];
    col_to_name(a.col, col, sizeof(col));
    if (include_sheet) {
        snprintf(buf, sz, "%c:%s%d", (char)('A' + a.sheet), col, a.row + 1);
    } else {
        snprintf(buf, sz, "%s%d", col, a.row + 1);
    }
}

bool parse_addr(const char *s, int default_sheet, CellAddr *out, size_t *consumed) {
    if (!s || !out) return false;
    const char *p = s;
    int sheet = default_sheet;

    /* Optional $ before sheet */
    const char *save = p;
    if (*p == '$') p++;
    if (isalpha((unsigned char)p[0]) && p[1] == ':') {
        sheet = toupper((unsigned char)p[0]) - 'A';
        p += 2;
    } else {
        p = save;
    }

    if (*p == '$') p++;
    size_t col_len = 0;
    int col = name_to_col(p, &col_len);
    if (col < 0) return false;
    p += col_len;

    if (*p == '$') p++;
    if (!isdigit((unsigned char)*p)) return false;
    long row = 0;
    while (isdigit((unsigned char)*p)) {
        row = row * 10 + (*p - '0');
        if (row > MAX_ROWS) return false;
        p++;
    }
    if (row < 1 || row > MAX_ROWS) return false;
    /* Must not be immediately followed by identifier char */
    if (isalnum((unsigned char)*p) || *p == '_') return false;

    out->sheet = sheet;
    out->col = col;
    out->row = (int)(row - 1);
    if (consumed) *consumed = (size_t)(p - s);
    return addr_valid(*out);
}

void normalize_range(CellRange *r) {
    if (r->start.sheet > r->end.sheet) {
        int t = r->start.sheet; r->start.sheet = r->end.sheet; r->end.sheet = t;
    }
    if (r->start.col > r->end.col) {
        int t = r->start.col; r->start.col = r->end.col; r->end.col = t;
    }
    if (r->start.row > r->end.row) {
        int t = r->start.row; r->start.row = r->end.row; r->end.row = t;
    }
}

bool parse_range(Workbook *wb, const char *s, int default_sheet, CellRange *out) {
    if (!s || !out) return false;
    while (isspace((unsigned char)*s)) s++;
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", s);
    size_t len = strlen(buf);
    while (len > 0 && isspace((unsigned char)buf[len - 1])) buf[--len] = '\0';
    if (len == 0) return false;

    /* Check named range first */
    if (wb) {
        const NamedRange *nr = wb_find_name(wb, buf);
        if (nr) {
            *out = nr->range;
            normalize_range(out);
            return true;
        }
    }

    CellAddr a, b;
    size_t c1 = 0;
    if (!parse_addr(buf, default_sheet, &a, &c1)) return false;
    const char *p = buf + c1;
    if (*p == '\0') {
        out->start = a;
        out->end = a;
        return true;
    }
    if (p[0] == '.' && p[1] == '.') {
        p += 2;
    } else if (p[0] == '.' || p[0] == ':') {
        p += 1;
    } else {
        return false;
    }
    size_t c2 = 0;
    if (!parse_addr(p, a.sheet, &b, &c2)) return false;
    if (p[c2] != '\0') return false;
    out->start = a;
    out->end = b;
    normalize_range(out);
    return true;
}

/* ---- Cell storage ---- */

Cell *wb_get_cell(const Workbook *wb, CellAddr addr) {
    if (!wb || !addr_valid(addr)) return NULL;
    uint32_t h = addr_hash(addr);
    for (Cell *c = wb->buckets[h]; c; c = c->next) {
        if (addr_eq(c->addr, addr)) return c;
    }
    return NULL;
}

Cell *wb_ensure_cell(Workbook *wb, CellAddr addr) {
    if (!wb || !addr_valid(addr)) return NULL;
    Cell *c = wb_get_cell(wb, addr);
    if (c) return c;
    c = calloc(1, sizeof(Cell));
    if (!c) return NULL;
    c->addr = addr;
    c->type = CELL_EMPTY;
    c->fmt = FMT_DEFAULT;
    c->decimals = 2;
    uint32_t h = addr_hash(addr);
    c->next = wb->buckets[h];
    wb->buckets[h] = c;
    wb->cell_count++;
    if (addr.sheet + 1 > wb->sheet_count) {
        wb->sheet_count = addr.sheet + 1;
    }
    return c;
}

void wb_delete_cell(Workbook *wb, CellAddr addr) {
    if (!wb || !addr_valid(addr)) return;
    uint32_t h = addr_hash(addr);
    Cell **pp = &wb->buckets[h];
    while (*pp) {
        if (addr_eq((*pp)->addr, addr)) {
            Cell *dead = *pp;
            *pp = dead->next;
            free(dead);
            wb->cell_count--;
            wb->dirty = true;
            return;
        }
        pp = &(*pp)->next;
    }
}

void wb_set_number(Workbook *wb, CellAddr addr, double num) {
    Cell *c = wb_ensure_cell(wb, addr);
    if (!c) return;
    c->type = CELL_NUMBER;
    c->val = val_num(num);
    snprintf(c->raw, sizeof(c->raw), "%.15g", num);
    wb->dirty = true;
}

void wb_set_label(Workbook *wb, CellAddr addr, char prefix, const char *text) {
    Cell *c = wb_ensure_cell(wb, addr);
    if (!c) return;
    if (prefix != '\'' && prefix != '"' && prefix != '^' && prefix != '\\') {
        prefix = wb->default_label_prefix;
    }
    c->type = CELL_LABEL;
    snprintf(c->raw, sizeof(c->raw), "%c%s", prefix, text ? text : "");
    c->val = val_str(text ? text : "");
    wb->dirty = true;
}

void wb_set_formula(Workbook *wb, CellAddr addr, const char *expr) {
    Cell *c = wb_ensure_cell(wb, addr);
    if (!c) return;
    c->type = CELL_FORMULA;
    snprintf(c->raw, sizeof(c->raw), "%s", expr ? expr : "");
    c->val = val_empty();
    wb->dirty = true;
}

void wb_set_input(Workbook *wb, CellAddr addr, const char *input) {
    if (!wb || !addr_valid(addr)) return;
    if (!input || input[0] == '\0') {
        wb_delete_cell(wb, addr);
        if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
        return;
    }

    char c0 = input[0];
    if (c0 == '\'' || c0 == '"' || c0 == '^' || c0 == '\\') {
        wb_set_label(wb, addr, c0, input + 1);
    } else {
        double num = 0.0;
        if (looks_like_number(input, &num)) {
            wb_set_number(wb, addr, num);
        } else if (looks_like_formula(input)) {
            wb_set_formula(wb, addr, input);
        } else {
            wb_set_label(wb, addr, wb->default_label_prefix, input);
        }
    }
    if (wb->auto_recalc) {
        wb_recalc(wb);
    } else {
        wb->needs_recalc = true;
    }
}

void wb_set_cell_format(Workbook *wb, CellAddr addr, CellFormat fmt, uint8_t decimals) {
    Cell *c = wb_ensure_cell(wb, addr);
    if (!c) return;
    c->fmt = fmt;
    c->decimals = decimals > 15 ? 15 : decimals;
    wb->dirty = true;
}

/* ---- Column width ---- */

int wb_get_col_width(const Workbook *wb, int sheet, int col) {
    if (!wb || sheet < 0 || sheet >= MAX_SHEETS || col < 0 || col >= MAX_COLS) return 9;
    if (wb->col_hidden[sheet][col]) return 0;
    return wb->col_width[sheet][col] > 0 ? wb->col_width[sheet][col] : wb->default_col_width;
}

void wb_set_col_width(Workbook *wb, int sheet, int col, int width) {
    if (!wb || sheet < 0 || sheet >= MAX_SHEETS || col < 0 || col >= MAX_COLS) return;
    if (width < 0) width = 0;
    if (width > 72) width = 72;
    wb->col_width[sheet][col] = width;
    wb->dirty = true;
}

/* ---- Lotus Serial Dates (1 = 1900-01-01, with Lotus 1900-02-29 bug) ---- */

static bool is_greg_leap(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static int days_in_month(int y, int m) {
    static const int dm[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m < 1 || m > 12) return 30;
    if (m == 2 && is_greg_leap(y)) return 29;
    return dm[m - 1];
}

double lotus_date_serial(int year, int month, int day) {
    /* Accept Lotus 2-digit/3-digit year convention: 0..199 => 1900 + year */
    if (year >= 0 && year < 200) year += 1900;
    if (year < 1900 || year > 2099 || month < 1 || month > 12 || day < 1 || day > 31) {
        return -1.0;
    }
    int serial = 0;
    for (int y = 1900; y < year; y++) {
        serial += is_greg_leap(y) ? 366 : 365;
    }
    for (int m = 1; m < month; m++) {
        serial += days_in_month(year, m);
    }
    serial += day;
    /* Lotus 1-2-3 historically treated 1900 as a leap year (day 60 = Feb 29, 1900) */
    if (year > 1900 || month > 2) {
        serial += 1;
    }
    return (double)serial;
}

void lotus_serial_to_ymd(int serial, int *year, int *month, int *day) {
    if (serial < 1) { *year = 1900; *month = 1; *day = 1; return; }
    if (serial == 60) { *year = 1900; *month = 2; *day = 29; return; }
    int s = serial > 60 ? serial - 1 : serial;
    int y = 1900;
    while (1) {
        int dy = is_greg_leap(y) ? 366 : 365;
        if (s <= dy) break;
        s -= dy;
        y++;
    }
    int m = 1;
    while (m <= 12) {
        int dm = days_in_month(y, m);
        if (s <= dm) break;
        s -= dm;
        m++;
    }
    *year = y;
    *month = m;
    *day = s;
}

int lotus_today_serial(void) {
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    return (int)lotus_date_serial(tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
}

/* ---- Formatting ---- */

static void insert_commas(const char *num_str, char *out, size_t out_sz) {
    bool neg = (num_str[0] == '-');
    const char *p = neg ? num_str + 1 : num_str;
    const char *dot = strchr(p, '.');
    size_t int_len = dot ? (size_t)(dot - p) : strlen(p);

    char tmp[128];
    size_t idx = 0;
    if (neg && idx + 1 < sizeof(tmp)) tmp[idx++] = '-';
    for (size_t i = 0; i < int_len && idx + 2 < sizeof(tmp); i++) {
        if (i > 0 && ((int_len - i) % 3) == 0) tmp[idx++] = ',';
        tmp[idx++] = p[i];
    }
    if (dot) {
        while (*dot && idx + 1 < sizeof(tmp)) tmp[idx++] = *dot++;
    }
    tmp[idx] = '\0';
    snprintf(out, out_sz, "%s", tmp);
}

const char *format_name_short(CellFormat fmt, uint8_t decimals, char *buf, size_t sz) {
    switch (fmt) {
        case FMT_FIXED:      snprintf(buf, sz, "(F%u)", decimals); break;
        case FMT_SCI:        snprintf(buf, sz, "(S%u)", decimals); break;
        case FMT_CURRENCY:   snprintf(buf, sz, "(C%u)", decimals); break;
        case FMT_COMMA:      snprintf(buf, sz, "(,%u)", decimals); break;
        case FMT_GENERAL:    snprintf(buf, sz, "(G)"); break;
        case FMT_PLUSMINUS:  snprintf(buf, sz, "(+)"); break;
        case FMT_PERCENT:    snprintf(buf, sz, "(P%u)", decimals); break;
        case FMT_DATE_LONG:  snprintf(buf, sz, "(D1)"); break;
        case FMT_DATE_SHORT: snprintf(buf, sz, "(D2)"); break;
        case FMT_DATE_MONTH: snprintf(buf, sz, "(D3)"); break;
        case FMT_TIME:       snprintf(buf, sz, "(D7)"); break;
        case FMT_TEXT:       snprintf(buf, sz, "(T)"); break;
        case FMT_HIDDEN:     snprintf(buf, sz, "(H)"); break;
        default:             buf[0] = '\0'; break;
    }
    return buf;
}

void wb_format_number(double v, CellFormat fmt, uint8_t decimals, int width, char *out, size_t out_sz) {
    static const char *months[12] = {
        "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"
    };
    if (isnan(v) || isinf(v)) {
        snprintf(out, out_sz, "%*s", width, "ERR");
        return;
    }
    if (fabs(v) < 1e-12) v = 0.0; /* avoid -0 */

    char raw[128] = "";
    char tmp[128] = "";

    switch (fmt) {
        case FMT_HIDDEN:
            snprintf(out, out_sz, "%*s", width, "");
            return;
        case FMT_FIXED:
            snprintf(raw, sizeof(raw), "%.*f", decimals, v);
            break;
        case FMT_SCI:
            snprintf(raw, sizeof(raw), "%.*E", decimals, v);
            break;
        case FMT_COMMA:
            if (v < 0) {
                snprintf(tmp, sizeof(tmp), "%.*f", decimals, -v);
                char cm[128];
                insert_commas(tmp, cm, sizeof(cm));
                snprintf(raw, sizeof(raw), "(%s)", cm);
            } else {
                snprintf(tmp, sizeof(tmp), "%.*f", decimals, v);
                insert_commas(tmp, raw, sizeof(raw));
            }
            break;
        case FMT_CURRENCY:
            if (v < 0) {
                snprintf(tmp, sizeof(tmp), "%.*f", decimals, -v);
                char cm[128];
                insert_commas(tmp, cm, sizeof(cm));
                snprintf(raw, sizeof(raw), "($%s)", cm);
            } else {
                snprintf(tmp, sizeof(tmp), "%.*f", decimals, v);
                char cm[128];
                insert_commas(tmp, cm, sizeof(cm));
                snprintf(raw, sizeof(raw), "$%s", cm);
            }
            break;
        case FMT_PERCENT:
            snprintf(raw, sizeof(raw), "%.*f%%", decimals, v * 100.0);
            break;
        case FMT_PLUSMINUS: {
            int n = (int)v;
            int lim = width > 1 ? width - 1 : 1;
            if (n == 0) {
                snprintf(raw, sizeof(raw), ".");
            } else {
                char ch = n > 0 ? '+' : '-';
                int cnt = abs(n);
                if (cnt > lim) cnt = lim;
                for (int i = 0; i < cnt; i++) raw[i] = ch;
                raw[cnt] = '\0';
            }
            snprintf(out, out_sz, "%-*s", width, raw);
            return;
        }
        case FMT_DATE_LONG: {
            int y, m, d;
            lotus_serial_to_ymd((int)floor(v), &y, &m, &d);
            snprintf(raw, sizeof(raw), "%02d-%s-%02d", d, months[(m - 1) % 12], y % 100);
            break;
        }
        case FMT_DATE_SHORT: {
            int y, m, d;
            lotus_serial_to_ymd((int)floor(v), &y, &m, &d);
            snprintf(raw, sizeof(raw), "%02d-%s", d, months[(m - 1) % 12]);
            break;
        }
        case FMT_DATE_MONTH: {
            int y, m, d;
            lotus_serial_to_ymd((int)floor(v), &y, &m, &d);
            snprintf(raw, sizeof(raw), "%s-%02d", months[(m - 1) % 12], y % 100);
            break;
        }
        case FMT_TIME: {
            double frac = v - floor(v);
            if (frac < 0) frac = 0;
            int total_sec = (int)llround(frac * 86400.0) % 86400;
            int hh = total_sec / 3600;
            int mm = (total_sec % 3600) / 60;
            const char *ampm = hh >= 12 ? "PM" : "AM";
            int h12 = hh % 12; if (h12 == 0) h12 = 12;
            snprintf(raw, sizeof(raw), "%02d:%02d %s", h12, mm, ampm);
            break;
        }
        case FMT_GENERAL:
        default: {
            int max_chars = width > 1 ? width - 1 : 1;
            snprintf(raw, sizeof(raw), "%.10g", v);
            if ((int)strlen(raw) > max_chars) {
                snprintf(raw, sizeof(raw), "%.*g", max_chars > 4 ? max_chars - 2 : 1, v);
            }
            if ((int)strlen(raw) > max_chars) {
                snprintf(raw, sizeof(raw), "%.2E", v);
            }
            break;
        }
    }

    int len = (int)strlen(raw);
    if (len >= width && width > 1) {
        /* Lotus 1-2-3 displays asterisks when a formatted number doesn't fit */
        int stars = width - 1;
        if (stars < 1) stars = 1;
        if (stars >= (int)out_sz) stars = (int)out_sz - 1;
        memset(out, '*', (size_t)stars);
        if (stars < (int)out_sz - 1) { out[stars] = ' '; out[stars + 1] = '\0'; }
        else out[stars] = '\0';
    } else {
        /* Right-aligned with 1 trailing space, authentic 1-2-3 style */
        int pad = width - 1 - len;
        if (pad < 0) pad = 0;
        snprintf(out, out_sz, "%*s%s ", pad, "", raw);
    }
}

void wb_format_cell(const Workbook *wb, const Cell *c, int width, char *out, size_t out_sz) {
    if (width <= 0 || out_sz == 0) {
        if (out_sz > 0) out[0] = '\0';
        return;
    }
    if (!c || c->type == CELL_EMPTY) {
        snprintf(out, out_sz, "%*s", width, "");
        return;
    }

    CellFormat eff_fmt = (c->fmt == FMT_DEFAULT) ? wb->global_fmt : c->fmt;
    uint8_t eff_dec = (c->fmt == FMT_DEFAULT) ? wb->global_decimals : c->decimals;

    if (eff_fmt == FMT_HIDDEN) {
        snprintf(out, out_sz, "%*s", width, "");
        return;
    }
    if (eff_fmt == FMT_TEXT && c->type == CELL_FORMULA) {
        snprintf(out, out_sz, "%-*.*s", width, width, c->raw);
        return;
    }

    if (c->type == CELL_LABEL) {
        char prefix = c->raw[0];
        const char *txt = (prefix == '\'' || prefix == '"' || prefix == '^' || prefix == '\\')
                              ? c->raw + 1 : c->raw;
        int tlen = (int)strlen(txt);
        if (prefix == '\\' && tlen > 0) {
            int lim = width < (int)out_sz - 1 ? width : (int)out_sz - 1;
            for (int i = 0; i < lim; i++) out[i] = txt[i % tlen];
            out[lim] = '\0';
        } else if (prefix == '"') {
            if (tlen >= width) snprintf(out, out_sz, "%.*s", width, txt);
            else snprintf(out, out_sz, "%*s%s", width - tlen, "", txt);
        } else if (prefix == '^') {
            if (tlen >= width) snprintf(out, out_sz, "%.*s", width, txt);
            else {
                int left = (width - tlen) / 2;
                int right = width - tlen - left;
                snprintf(out, out_sz, "%*s%s%*s", left, "", txt, right, "");
            }
        } else {
            snprintf(out, out_sz, "%-*.*s", width, width, txt);
        }
        return;
    }

    /* Number or formula result */
    switch (c->val.type) {
        case VAL_NUM:
            wb_format_number(c->val.num, eff_fmt, eff_dec, width, out, out_sz);
            break;
        case VAL_STR:
            snprintf(out, out_sz, "%-*.*s", width, width, c->val.str);
            break;
        case VAL_ERR:
            snprintf(out, out_sz, "%*s ", width > 1 ? width - 1 : width, "ERR");
            break;
        case VAL_NA:
            snprintf(out, out_sz, "%*s ", width > 1 ? width - 1 : width, "NA");
            break;
        default:
            snprintf(out, out_sz, "%*s", width, "");
            break;
    }
}

/* ---- Formula reference rewriting (for Copy / Move / Insert / Delete) ---- */

void rewrite_formula_refs(const char *src, char *dst, size_t dst_sz,
                          int dsheet, int dcol, int drow) {
    if (!src || !dst || dst_sz == 0) return;
    size_t out = 0;
    const char *p = src;
    bool in_str = false;

    while (*p && out + 1 < dst_sz) {
        if (*p == '"') {
            in_str = !in_str;
            dst[out++] = *p++;
            continue;
        }
        if (in_str) {
            dst[out++] = *p++;
            continue;
        }

        /* Skip @function names */
        if (*p == '@') {
            dst[out++] = *p++;
            while (*p && (isalnum((unsigned char)*p) || *p == '_') && out + 1 < dst_sz) {
                dst[out++] = *p++;
            }
            continue;
        }

        /* Skip #AND# / #OR# / #NOT# */
        if (*p == '#') {
            dst[out++] = *p++;
            while (*p && *p != '#' && out + 1 < dst_sz) dst[out++] = *p++;
            if (*p == '#' && out + 1 < dst_sz) dst[out++] = *p++;
            continue;
        }

        /* Check if a cell reference starts here (not preceded by alnum/_) */
        bool prev_ident = (p > src) && (isalnum((unsigned char)p[-1]) || p[-1] == '_');
        if (!prev_ident && (*p == '$' || isalpha((unsigned char)*p))) {
            const char *q = p;
            bool has_sheet = false, abs_sheet = false;
            int sh = 0;

            const char *qs = q;
            if (*q == '$') { abs_sheet = true; q++; }
            if (isalpha((unsigned char)q[0]) && q[1] == ':') {
                has_sheet = true;
                sh = toupper((unsigned char)q[0]) - 'A';
                q += 2;
            } else {
                q = qs;
                abs_sheet = false;
            }

            bool abs_col = false;
            if (*q == '$') { abs_col = true; q++; }
            size_t clen = 0;
            int col = name_to_col(q, &clen);
            if (col >= 0) {
                q += clen;
                bool abs_row = false;
                if (*q == '$') { abs_row = true; q++; }
                if (isdigit((unsigned char)*q)) {
                    long row = 0;
                    while (isdigit((unsigned char)*q)) {
                        row = row * 10 + (*q - '0');
                        q++;
                    }
                    if (row >= 1 && row <= MAX_ROWS && !isalnum((unsigned char)*q) && *q != '_') {
                        int nsh  = has_sheet ? (abs_sheet ? sh : sh + dsheet) : 0;
                        int ncol = abs_col ? col : col + dcol;
                        int nrow = abs_row ? (int)(row - 1) : (int)(row - 1) + drow;
                        char rep[32];
                        if ((has_sheet && (nsh < 0 || nsh >= MAX_SHEETS)) ||
                            ncol < 0 || ncol >= MAX_COLS || nrow < 0 || nrow >= MAX_ROWS) {
                            snprintf(rep, sizeof(rep), "@ERR");
                        } else {
                            char cname[4];
                            col_to_name(ncol, cname, sizeof(cname));
                            if (has_sheet) {
                                snprintf(rep, sizeof(rep), "%s%c:%s%s%s%d",
                                         abs_sheet ? "$" : "", (char)('A' + nsh),
                                         abs_col ? "$" : "", cname,
                                         abs_row ? "$" : "", nrow + 1);
                            } else {
                                snprintf(rep, sizeof(rep), "%s%s%s%d",
                                         abs_col ? "$" : "", cname,
                                         abs_row ? "$" : "", nrow + 1);
                            }
                        }
                        size_t rlen = strlen(rep);
                        if (out + rlen < dst_sz) {
                            memcpy(dst + out, rep, rlen);
                            out += rlen;
                        }
                        p = q;
                        continue;
                    }
                }
            }
        }

        dst[out++] = *p++;
    }
    dst[out] = '\0';
}

/* ---- Range & Worksheet operations ---- */

void wb_erase_range(Workbook *wb, CellRange r) {
    normalize_range(&r);
    for (int s = r.start.sheet; s <= r.end.sheet; s++)
        for (int c = r.start.col; c <= r.end.col; c++)
            for (int row = r.start.row; row <= r.end.row; row++)
                wb_delete_cell(wb, (CellAddr){s, c, row});
    if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
}

void wb_format_range(Workbook *wb, CellRange r, CellFormat fmt, uint8_t decimals) {
    normalize_range(&r);
    for (int s = r.start.sheet; s <= r.end.sheet; s++)
        for (int c = r.start.col; c <= r.end.col; c++)
            for (int row = r.start.row; row <= r.end.row; row++)
                wb_set_cell_format(wb, (CellAddr){s, c, row}, fmt, decimals);
}

void wb_label_prefix_range(Workbook *wb, CellRange r, char prefix) {
    normalize_range(&r);
    for (int s = r.start.sheet; s <= r.end.sheet; s++) {
        for (int c = r.start.col; c <= r.end.col; c++) {
            for (int row = r.start.row; row <= r.end.row; row++) {
                Cell *cell = wb_get_cell(wb, (CellAddr){s, c, row});
                if (cell && cell->type == CELL_LABEL) {
                    const char *txt = cell->raw;
                    if (*txt == '\'' || *txt == '"' || *txt == '^' || *txt == '\\') txt++;
                    char copy[MAX_RAW_LEN];
                    snprintf(copy, sizeof(copy), "%s", txt);
                    wb_set_label(wb, cell->addr, prefix, copy);
                }
            }
        }
    }
}

typedef struct {
    int ds, dc, dr;
    CellType type;
    char raw[MAX_RAW_LEN];
    Value val;
    CellFormat fmt;
    uint8_t decimals;
} SavedCell;

static SavedCell *snapshot_range(const Workbook *wb, CellRange src, size_t *out_n) {
    size_t cap = 64, n = 0;
    SavedCell *arr = malloc(cap * sizeof(SavedCell));
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        for (Cell *c = wb->buckets[i]; c; c = c->next) {
            if (c->addr.sheet >= src.start.sheet && c->addr.sheet <= src.end.sheet &&
                c->addr.col   >= src.start.col   && c->addr.col   <= src.end.col   &&
                c->addr.row   >= src.start.row   && c->addr.row   <= src.end.row) {
                if (n == cap) {
                    cap *= 2;
                    arr = realloc(arr, cap * sizeof(SavedCell));
                }
                SavedCell sc;
                sc.ds = c->addr.sheet - src.start.sheet;
                sc.dc = c->addr.col   - src.start.col;
                sc.dr = c->addr.row   - src.start.row;
                sc.type = c->type;
                snprintf(sc.raw, sizeof(sc.raw), "%s", c->raw);
                sc.val = c->val;
                sc.fmt = c->fmt;
                sc.decimals = c->decimals;
                arr[n++] = sc;
            }
        }
    }
    *out_n = n;
    return arr;
}

void wb_copy_range(Workbook *wb, CellRange src, CellAddr dst) {
    normalize_range(&src);
    size_t n = 0;
    SavedCell *arr = snapshot_range(wb, src, &n);
    int dsheet = dst.sheet - src.start.sheet;
    int dcol   = dst.col   - src.start.col;
    int drow   = dst.row   - src.start.row;

    for (size_t i = 0; i < n; i++) {
        CellAddr target = { dst.sheet + arr[i].ds, dst.col + arr[i].dc, dst.row + arr[i].dr };
        if (!addr_valid(target)) continue;
        Cell *c = wb_ensure_cell(wb, target);
        c->type = arr[i].type;
        c->fmt = arr[i].fmt;
        c->decimals = arr[i].decimals;
        if (arr[i].type == CELL_FORMULA) {
            rewrite_formula_refs(arr[i].raw, c->raw, sizeof(c->raw), dsheet, dcol, drow);
        } else {
            snprintf(c->raw, sizeof(c->raw), "%s", arr[i].raw);
            c->val = arr[i].val;
        }
    }
    free(arr);
    wb->dirty = true;
    if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
}

void wb_move_range(Workbook *wb, CellRange src, CellAddr dst) {
    normalize_range(&src);
    size_t n = 0;
    SavedCell *arr = snapshot_range(wb, src, &n);
    int dsheet = dst.sheet - src.start.sheet;
    int dcol   = dst.col   - src.start.col;
    int drow   = dst.row   - src.start.row;

    /* Clear source range first */
    for (int s = src.start.sheet; s <= src.end.sheet; s++)
        for (int c = src.start.col; c <= src.end.col; c++)
            for (int r = src.start.row; r <= src.end.row; r++)
                wb_delete_cell(wb, (CellAddr){s, c, r});

    for (size_t i = 0; i < n; i++) {
        CellAddr target = { dst.sheet + arr[i].ds, dst.col + arr[i].dc, dst.row + arr[i].dr };
        if (!addr_valid(target)) continue;
        Cell *c = wb_ensure_cell(wb, target);
        c->type = arr[i].type;
        c->fmt = arr[i].fmt;
        c->decimals = arr[i].decimals;
        if (arr[i].type == CELL_FORMULA) {
            rewrite_formula_refs(arr[i].raw, c->raw, sizeof(c->raw), dsheet, dcol, drow);
        } else {
            snprintf(c->raw, sizeof(c->raw), "%s", arr[i].raw);
            c->val = arr[i].val;
        }
    }
    free(arr);
    wb->dirty = true;
    if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
}

void wb_value_range(Workbook *wb, CellRange src, CellAddr dst) {
    normalize_range(&src);
    wb_recalc(wb);
    size_t n = 0;
    SavedCell *arr = snapshot_range(wb, src, &n);
    for (size_t i = 0; i < n; i++) {
        CellAddr target = { dst.sheet + arr[i].ds, dst.col + arr[i].dc, dst.row + arr[i].dr };
        if (!addr_valid(target)) continue;
        if (arr[i].val.type == VAL_NUM) {
            wb_set_number(wb, target, arr[i].val.num);
            wb_set_cell_format(wb, target, arr[i].fmt, arr[i].decimals);
        } else if (arr[i].val.type == VAL_STR) {
            wb_set_label(wb, target, wb->default_label_prefix, arr[i].val.str);
        }
    }
    free(arr);
    if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
}

void wb_transpose_range(Workbook *wb, CellRange src, CellAddr dst) {
    normalize_range(&src);
    wb_recalc(wb);
    size_t n = 0;
    SavedCell *arr = snapshot_range(wb, src, &n);
    for (size_t i = 0; i < n; i++) {
        CellAddr target = { dst.sheet + arr[i].ds, dst.col + arr[i].dr, dst.row + arr[i].dc };
        if (!addr_valid(target)) continue;
        if (arr[i].val.type == VAL_NUM) {
            wb_set_number(wb, target, arr[i].val.num);
            wb_set_cell_format(wb, target, arr[i].fmt, arr[i].decimals);
        } else if (arr[i].val.type == VAL_STR) {
            wb_set_label(wb, target, wb->default_label_prefix, arr[i].val.str);
        }
    }
    free(arr);
    if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
}

void wb_fill_range(Workbook *wb, CellRange r, double start, double step, double stop) {
    normalize_range(&r);
    double v = start;
    for (int s = r.start.sheet; s <= r.end.sheet; s++) {
        for (int c = r.start.col; c <= r.end.col; c++) {
            for (int row = r.start.row; row <= r.end.row; row++) {
                if ((step > 0 && v > stop + 1e-12) || (step < 0 && v < stop - 1e-12)) {
                    goto done;
                }
                wb_set_number(wb, (CellAddr){s, c, row}, v);
                v += step;
            }
        }
    }
done:
    if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
}

/* Simple row sort on a single sheet */
typedef struct {
    int orig_row;
    Value key;
} SortRow;

static bool g_sort_asc = true;
static int cmp_sort_row(const void *a, const void *b) {
    const SortRow *ra = a, *rb = b;
    int r = 0;
    if (ra->key.type == VAL_NUM && rb->key.type == VAL_NUM) {
        r = (ra->key.num < rb->key.num) ? -1 : (ra->key.num > rb->key.num ? 1 : 0);
    } else if (ra->key.type == VAL_STR && rb->key.type == VAL_STR) {
        r = strcasecmp(ra->key.str, rb->key.str);
    } else {
        r = (int)ra->key.type - (int)rb->key.type;
    }
    return g_sort_asc ? r : -r;
}

void wb_sort_range(Workbook *wb, CellRange r, int key_col, bool ascending) {
    normalize_range(&r);
    int s = r.start.sheet;
    int nrows = r.end.row - r.start.row + 1;
    int ncols = r.end.col - r.start.col + 1;
    if (nrows <= 1 || ncols <= 0) return;

    wb_recalc(wb);
    SortRow *order = calloc((size_t)nrows, sizeof(SortRow));
    for (int i = 0; i < nrows; i++) {
        order[i].orig_row = r.start.row + i;
        Cell *kc = wb_get_cell(wb, (CellAddr){s, key_col, r.start.row + i});
        order[i].key = kc ? kc->val : val_empty();
    }
    g_sort_asc = ascending;
    qsort(order, (size_t)nrows, sizeof(SortRow), cmp_sort_row);

    /* Snapshot cells in range */
    Cell *grid = calloc((size_t)(nrows * ncols), sizeof(Cell));
    for (int i = 0; i < nrows; i++) {
        for (int j = 0; j < ncols; j++) {
            Cell *c = wb_get_cell(wb, (CellAddr){s, r.start.col + j, r.start.row + i});
            if (c) grid[i * ncols + j] = *c;
        }
    }
    for (int i = 0; i < nrows; i++) {
        int src_i = order[i].orig_row - r.start.row;
        for (int j = 0; j < ncols; j++) {
            CellAddr dst = {s, r.start.col + j, r.start.row + i};
            Cell *sc = &grid[src_i * ncols + j];
            if (sc->type == CELL_EMPTY) {
                wb_delete_cell(wb, dst);
            } else {
                Cell *dc = wb_ensure_cell(wb, dst);
                dc->type = sc->type;
                snprintf(dc->raw, sizeof(dc->raw), "%s", sc->raw);
                dc->val = sc->val;
                dc->fmt = sc->fmt;
                dc->decimals = sc->decimals;
            }
        }
    }
    free(grid);
    free(order);
    wb->dirty = true;
    if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
}

/* Generic structural shift helper */
static void shift_cells(Workbook *wb, int sheet, int axis, int pos, int delta) {
    /* axis: 0=row, 1=col, 2=sheet */
    size_t n = wb->cell_count;
    Cell *tmp = calloc(n + 1, sizeof(Cell));
    size_t k = 0;
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        Cell *c = wb->buckets[i];
        while (c) {
            Cell *next = c->next;
            tmp[k++] = *c;
            free(c);
            c = next;
        }
        wb->buckets[i] = NULL;
    }
    wb->cell_count = 0;

    for (size_t i = 0; i < k; i++) {
        CellAddr a = tmp[i].addr;
        bool drop = false;
        if (axis == 0 && a.sheet == sheet) {
            if (delta < 0 && a.row == pos) drop = true;
            else if (a.row >= pos) a.row += delta;
        } else if (axis == 1 && a.sheet == sheet) {
            if (delta < 0 && a.col == pos) drop = true;
            else if (a.col >= pos) a.col += delta;
        } else if (axis == 2) {
            if (delta < 0 && a.sheet == pos) drop = true;
            else if (a.sheet >= pos) a.sheet += delta;
        }
        if (drop || !addr_valid(a)) continue;
        Cell *nc = wb_ensure_cell(wb, a);
        nc->type = tmp[i].type;
        snprintf(nc->raw, sizeof(nc->raw), "%s", tmp[i].raw);
        nc->val = tmp[i].val;
        nc->fmt = tmp[i].fmt;
        nc->decimals = tmp[i].decimals;
    }
    free(tmp);
    wb->dirty = true;
    if (wb->auto_recalc) wb_recalc(wb); else wb->needs_recalc = true;
}

void wb_insert_row(Workbook *wb, int sheet, int row) { shift_cells(wb, sheet, 0, row, +1); }
void wb_delete_row(Workbook *wb, int sheet, int row) { shift_cells(wb, sheet, 0, row, -1); }
void wb_insert_col(Workbook *wb, int sheet, int col) {
    for (int c = MAX_COLS - 1; c > col; c--) {
        wb->col_width[sheet][c] = wb->col_width[sheet][c - 1];
        wb->col_hidden[sheet][c] = wb->col_hidden[sheet][c - 1];
    }
    wb->col_width[sheet][col] = 0;
    wb->col_hidden[sheet][col] = false;
    shift_cells(wb, sheet, 1, col, +1);
}
void wb_delete_col(Workbook *wb, int sheet, int col) {
    for (int c = col; c < MAX_COLS - 1; c++) {
        wb->col_width[sheet][c] = wb->col_width[sheet][c + 1];
        wb->col_hidden[sheet][c] = wb->col_hidden[sheet][c + 1];
    }
    wb->col_width[sheet][MAX_COLS - 1] = 0;
    shift_cells(wb, sheet, 1, col, -1);
}
void wb_insert_sheet(Workbook *wb, int sheet) {
    if (wb->sheet_count >= MAX_SHEETS) return;
    for (int s = MAX_SHEETS - 1; s > sheet; s--) {
        memcpy(wb->col_width[s], wb->col_width[s - 1], sizeof(wb->col_width[s]));
        memcpy(wb->col_hidden[s], wb->col_hidden[s - 1], sizeof(wb->col_hidden[s]));
    }
    memset(wb->col_width[sheet], 0, sizeof(wb->col_width[sheet]));
    memset(wb->col_hidden[sheet], 0, sizeof(wb->col_hidden[sheet]));
    wb->sheet_count++;
    shift_cells(wb, sheet, 2, sheet, +1);
}
void wb_delete_sheet(Workbook *wb, int sheet) {
    if (wb->sheet_count <= 1) return;
    for (int s = sheet; s < MAX_SHEETS - 1; s++) {
        memcpy(wb->col_width[s], wb->col_width[s + 1], sizeof(wb->col_width[s]));
        memcpy(wb->col_hidden[s], wb->col_hidden[s + 1], sizeof(wb->col_hidden[s]));
    }
    wb->sheet_count--;
    shift_cells(wb, sheet, 2, sheet, -1);
}

/* ---- Named ranges ---- */

bool wb_set_name(Workbook *wb, const char *name, CellRange r) {
    if (!wb || !name || !name[0]) return false;
    normalize_range(&r);
    for (int i = 0; i < wb->name_count; i++) {
        if (strcasecmp(wb->names[i].name, name) == 0) {
            wb->names[i].range = r;
            wb->dirty = true;
            return true;
        }
    }
    if (wb->name_count >= MAX_NAMED_RANGES) return false;
    snprintf(wb->names[wb->name_count].name, sizeof(wb->names[0].name), "%s", name);
    for (char *p = wb->names[wb->name_count].name; *p; p++) *p = (char)toupper((unsigned char)*p);
    wb->names[wb->name_count].range = r;
    wb->name_count++;
    wb->dirty = true;
    return true;
}

bool wb_delete_name(Workbook *wb, const char *name) {
    for (int i = 0; i < wb->name_count; i++) {
        if (strcasecmp(wb->names[i].name, name) == 0) {
            wb->names[i] = wb->names[wb->name_count - 1];
            wb->name_count--;
            wb->dirty = true;
            return true;
        }
    }
    return false;
}

const NamedRange *wb_find_name(const Workbook *wb, const char *name) {
    if (!wb || !name) return NULL;
    for (int i = 0; i < wb->name_count; i++) {
        if (strcasecmp(wb->names[i].name, name) == 0) return &wb->names[i];
    }
    return NULL;
}

/* ---- Undo ---- */

void wb_push_undo(Workbook *wb) {
    if (!wb) return;
    /* Cap undo depth to 20 snapshots */
    if (wb->undo_depth >= 20) {
        UndoSnapshot *cur = wb->undo_top;
        while (cur && cur->prev && cur->prev->prev) cur = cur->prev;
        if (cur && cur->prev) {
            free(cur->prev->entries);
            free(cur->prev);
            cur->prev = NULL;
            wb->undo_depth--;
        }
    }
    UndoSnapshot *snap = calloc(1, sizeof(UndoSnapshot));
    if (!snap) return;
    snap->count = wb->cell_count;
    snap->sheet_count = wb->sheet_count;
    snap->default_col_width = wb->default_col_width;
    if (snap->count > 0) {
        snap->entries = calloc(snap->count, sizeof(UndoEntry));
        size_t k = 0;
        for (int i = 0; i < CELL_HASH_SIZE; i++) {
            for (Cell *c = wb->buckets[i]; c; c = c->next) {
                snap->entries[k].addr = c->addr;
                snap->entries[k].type = c->type;
                snprintf(snap->entries[k].raw, sizeof(snap->entries[k].raw), "%s", c->raw);
                snap->entries[k].fmt = c->fmt;
                snap->entries[k].decimals = c->decimals;
                k++;
            }
        }
    }
    snap->prev = wb->undo_top;
    wb->undo_top = snap;
    wb->undo_depth++;
}

bool wb_undo(Workbook *wb) {
    if (!wb || !wb->undo_top) return false;
    UndoSnapshot *snap = wb->undo_top;
    wb->undo_top = snap->prev;
    wb->undo_depth--;

    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        Cell *c = wb->buckets[i];
        while (c) {
            Cell *next = c->next;
            free(c);
            c = next;
        }
        wb->buckets[i] = NULL;
    }
    wb->cell_count = 0;
    wb->sheet_count = snap->sheet_count;
    wb->default_col_width = snap->default_col_width;

    for (size_t i = 0; i < snap->count; i++) {
        UndoEntry *e = &snap->entries[i];
        Cell *c = wb_ensure_cell(wb, e->addr);
        c->type = e->type;
        snprintf(c->raw, sizeof(c->raw), "%s", e->raw);
        c->fmt = e->fmt;
        c->decimals = e->decimals;
        if (c->type == CELL_NUMBER) {
            double v = 0.0;
            looks_like_number(c->raw, &v);
            c->val = val_num(v);
        } else if (c->type == CELL_LABEL) {
            const char *txt = c->raw;
            if (*txt == '\'' || *txt == '"' || *txt == '^' || *txt == '\\') txt++;
            c->val = val_str(txt);
        }
    }
    free(snap->entries);
    free(snap);
    wb_recalc(wb);
    return true;
}
