#include "formula.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

bool looks_like_number(const char *s, double *out) {
    if (!s || !*s) return false;
    while (isspace((unsigned char)*s)) s++;
    if (!*s) return false;
    /* In Lotus 1-2-3, leading '+' followed by a cell ref is a formula, not a number,
       but plain numbers like 123, -45.6, .5, 1e-5 are numbers */
    if (*s == '+') return false;
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s) return false;
    while (isspace((unsigned char)*end)) end++;
    if (*end != '\0') return false;
    if (out) *out = v;
    return true;
}

bool looks_like_formula(const char *s) {
    if (!s || !*s) return false;
    char c = s[0];
    return c == '+' || c == '-' || c == '@' || c == '(' || c == '.' || c == '=' || c == '#';
}

/* ---- Recursive-descent parser ---- */

typedef struct {
    Workbook *wb;
    CellAddr ctx;
    const char *p;
} Parser;

typedef struct {
    bool is_range;
    CellRange range;
    Value val;
} ArgVal;

static void skip_ws(Parser *ps) {
    while (*ps->p && isspace((unsigned char)*ps->p)) ps->p++;
}

static Value parse_or(Parser *ps);

static bool val_is_err(Value v) { return v.type == VAL_ERR || v.type == VAL_NA; }

static Value propagate_err(Value a, Value b) {
    if (a.type == VAL_ERR || b.type == VAL_ERR) return val_err();
    if (a.type == VAL_NA  || b.type == VAL_NA)  return val_na();
    return val_empty();
}

static double to_num(Value v, bool *ok) {
    if (v.type == VAL_NUM) { *ok = true; return v.num; }
    if (v.type == VAL_EMPTY) { *ok = true; return 0.0; }
    if (v.type == VAL_STR) { *ok = true; return 0.0; } /* Lotus treats labels as 0 in arithmetic */
    *ok = false;
    return 0.0;
}

/* Collect numeric values from an ArgVal (scalar or 3D range) */
typedef struct {
    double *nums;
    size_t count;
    size_t cap;
    size_t non_empty;
    bool has_err;
    bool has_na;
} NumList;

static void nl_push(NumList *nl, double x) {
    if (nl->count == nl->cap) {
        nl->cap = nl->cap ? nl->cap * 2 : 32;
        nl->nums = realloc(nl->nums, nl->cap * sizeof(double));
    }
    nl->nums[nl->count++] = x;
}

static void collect_arg(Parser *ps, const ArgVal *av, NumList *nl) {
    if (av->is_range) {
        CellRange r = av->range;
        normalize_range(&r);
        for (int s = r.start.sheet; s <= r.end.sheet; s++) {
            for (int c = r.start.col; c <= r.end.col; c++) {
                for (int row = r.start.row; row <= r.end.row; row++) {
                    Cell *cell = wb_get_cell(ps->wb, (CellAddr){s, c, row});
                    if (!cell || cell->type == CELL_EMPTY) continue;
                    Value v = formula_eval_cell(ps->wb, cell);
                    nl->non_empty++;
                    if (v.type == VAL_ERR) nl->has_err = true;
                    else if (v.type == VAL_NA) nl->has_na = true;
                    else if (v.type == VAL_NUM) nl_push(nl, v.num);
                    else if (v.type == VAL_STR) nl_push(nl, 0.0);
                }
            }
        }
    } else {
        if (av->val.type == VAL_ERR) nl->has_err = true;
        else if (av->val.type == VAL_NA) nl->has_na = true;
        else if (av->val.type == VAL_NUM) { nl->non_empty++; nl_push(nl, av->val.num); }
        else if (av->val.type == VAL_STR) { nl->non_empty++; nl_push(nl, 0.0); }
    }
}

/* Parse a function argument: may be a 3D range (A1..B10, A:A1..C:B5, NAMED_RANGE) or an expression */
static ArgVal parse_arg(Parser *ps) {
    skip_ws(ps);
    ArgVal av;
    memset(&av, 0, sizeof(av));

    const char *save = ps->p;
    /* Try cell..cell range */
    CellAddr a, b;
    size_t c1 = 0;
    if (parse_addr(ps->p, ps->ctx.sheet, &a, &c1)) {
        const char *q = ps->p + c1;
        while (*q && isspace((unsigned char)*q)) q++;
        if ((q[0] == '.' && q[1] == '.') || q[0] == ':') {
            q += (q[0] == '.') ? 2 : 1;
            while (*q && isspace((unsigned char)*q)) q++;
            size_t c2 = 0;
            if (parse_addr(q, a.sheet, &b, &c2)) {
                const char *after = q + c2;
                while (*after && isspace((unsigned char)*after)) after++;
                if (*after == ',' || *after == ')' || *after == '\0') {
                    av.is_range = true;
                    av.range.start = a;
                    av.range.end = b;
                    normalize_range(&av.range);
                    ps->p = after;
                    return av;
                }
            }
        }
    }
    ps->p = save;

    /* Try standalone named range */
    if (isalpha((unsigned char)*ps->p) || *ps->p == '_') {
        const char *q = ps->p;
        while (isalnum((unsigned char)*q) || *q == '_') q++;
        const char *after = q;
        while (*after && isspace((unsigned char)*after)) after++;
        if (*after == ',' || *after == ')' || *after == '\0') {
            size_t nlen = (size_t)(q - ps->p);
            if (nlen > 0 && nlen < 32) {
                char nm[32];
                memcpy(nm, ps->p, nlen);
                nm[nlen] = '\0';
                const NamedRange *nr = wb_find_name(ps->wb, nm);
                if (nr) {
                    av.is_range = true;
                    av.range = nr->range;
                    ps->p = after;
                    return av;
                }
            }
        }
    }

    ps->p = save;
    av.is_range = false;
    av.val = parse_or(ps);
    return av;
}

static Value eval_at_function(Parser *ps, const char *fname, ArgVal *args, int argc) {
    /* Helper to require scalar double */
    #define ARG_NUM(idx, var) \
        double var = 0.0; \
        do { \
            if ((idx) >= argc) return val_err(); \
            Value _v = args[idx].is_range ? val_err() : args[idx].val; \
            if (val_is_err(_v)) return _v; \
            bool _ok = false; var = to_num(_v, &_ok); \
            if (!_ok) return val_err(); \
        } while (0)

    #define ARG_STR(idx, var) \
        const char *var = ""; \
        do { \
            if ((idx) >= argc) return val_err(); \
            Value _v = args[idx].is_range ? val_err() : args[idx].val; \
            if (val_is_err(_v)) return _v; \
            if (_v.type != VAL_STR) return val_err(); \
            var = _v.str; \
        } while (0)

    /* Constants & error values */
    if (strcasecmp(fname, "PI") == 0)    return val_num(M_PI);
    if (strcasecmp(fname, "TRUE") == 0)  return val_num(1.0);
    if (strcasecmp(fname, "FALSE") == 0) return val_num(0.0);
    if (strcasecmp(fname, "ERR") == 0)   return val_err();
    if (strcasecmp(fname, "NA") == 0)    return val_na();
    if (strcasecmp(fname, "RAND") == 0)  return val_num((double)rand() / ((double)RAND_MAX + 1.0));

    if (strcasecmp(fname, "TODAY") == 0) return val_num((double)lotus_today_serial());
    if (strcasecmp(fname, "NOW") == 0) {
        time_t now = time(NULL);
        struct tm t;
        localtime_r(&now, &t);
        double d = lotus_date_serial(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
        double frac = (t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec) / 86400.0;
        return val_num(d + frac);
    }

    /* Statistical & range aggregation functions */
    if (strcasecmp(fname, "SUM") == 0 || strcasecmp(fname, "AVG") == 0 ||
        strcasecmp(fname, "COUNT") == 0 || strcasecmp(fname, "MIN") == 0 ||
        strcasecmp(fname, "MAX") == 0 || strcasecmp(fname, "STD") == 0 ||
        strcasecmp(fname, "STDS") == 0 || strcasecmp(fname, "VAR") == 0 ||
        strcasecmp(fname, "VARS") == 0 || strcasecmp(fname, "PRODUCT") == 0) {
        NumList nl = {0};
        for (int i = 0; i < argc; i++) collect_arg(ps, &args[i], &nl);
        Value res = val_num(0.0);
        if (nl.has_err) { res = val_err(); }
        else if (nl.has_na) { res = val_na(); }
        else if (strcasecmp(fname, "COUNT") == 0) {
            res = val_num((double)nl.non_empty);
        } else if (strcasecmp(fname, "SUM") == 0) {
            double s = 0.0;
            for (size_t i = 0; i < nl.count; i++) s += nl.nums[i];
            res = val_num(s);
        } else if (strcasecmp(fname, "PRODUCT") == 0) {
            double p = nl.count ? 1.0 : 0.0;
            for (size_t i = 0; i < nl.count; i++) p *= nl.nums[i];
            res = val_num(p);
        } else if (strcasecmp(fname, "AVG") == 0) {
            if (nl.count == 0) res = val_err();
            else {
                double s = 0.0;
                for (size_t i = 0; i < nl.count; i++) s += nl.nums[i];
                res = val_num(s / (double)nl.count);
            }
        } else if (strcasecmp(fname, "MIN") == 0) {
            if (nl.count == 0) res = val_num(0.0);
            else {
                double m = nl.nums[0];
                for (size_t i = 1; i < nl.count; i++) if (nl.nums[i] < m) m = nl.nums[i];
                res = val_num(m);
            }
        } else if (strcasecmp(fname, "MAX") == 0) {
            if (nl.count == 0) res = val_num(0.0);
            else {
                double m = nl.nums[0];
                for (size_t i = 1; i < nl.count; i++) if (nl.nums[i] > m) m = nl.nums[i];
                res = val_num(m);
            }
        } else {
            bool sample = (strcasecmp(fname, "STDS") == 0 || strcasecmp(fname, "VARS") == 0);
            if (nl.count == 0 || (sample && nl.count < 2)) {
                res = val_err();
            } else {
                double s = 0.0;
                for (size_t i = 0; i < nl.count; i++) s += nl.nums[i];
                double mean = s / (double)nl.count;
                double sq = 0.0;
                for (size_t i = 0; i < nl.count; i++) {
                    double d = nl.nums[i] - mean;
                    sq += d * d;
                }
                double var = sq / (double)(sample ? nl.count - 1 : nl.count);
                if (strcasecmp(fname, "STD") == 0 || strcasecmp(fname, "STDS") == 0)
                    res = val_num(sqrt(var));
                else
                    res = val_num(var);
            }
        }
        free(nl.nums);
        return res;
    }

    if (strcasecmp(fname, "SUMPROD") == 0) {
        if (argc < 2) return val_err();
        NumList a = {0}, b = {0};
        collect_arg(ps, &args[0], &a);
        collect_arg(ps, &args[1], &b);
        Value res;
        if (a.has_err || b.has_err || a.count != b.count) res = val_err();
        else {
            double s = 0.0;
            for (size_t i = 0; i < a.count; i++) s += a.nums[i] * b.nums[i];
            res = val_num(s);
        }
        free(a.nums); free(b.nums);
        return res;
    }

    /* Logical & Info */
    if (strcasecmp(fname, "IF") == 0) {
        if (argc < 3) return val_err();
        Value cond = args[0].val;
        if (val_is_err(cond)) return cond;
        bool truth = (cond.type == VAL_NUM && cond.num != 0.0);
        return truth ? args[1].val : args[2].val;
    }
    if (strcasecmp(fname, "ISERR") == 0) {
        if (argc < 1) return val_err();
        return val_num(args[0].val.type == VAL_ERR ? 1.0 : 0.0);
    }
    if (strcasecmp(fname, "ISNA") == 0) {
        if (argc < 1) return val_err();
        return val_num(args[0].val.type == VAL_NA ? 1.0 : 0.0);
    }
    if (strcasecmp(fname, "ISNUMBER") == 0) {
        if (argc < 1) return val_err();
        return val_num((args[0].val.type == VAL_NUM || args[0].val.type == VAL_EMPTY) ? 1.0 : 0.0);
    }
    if (strcasecmp(fname, "ISSTRING") == 0) {
        if (argc < 1) return val_err();
        return val_num(args[0].val.type == VAL_STR ? 1.0 : 0.0);
    }
    if (strcasecmp(fname, "N") == 0) {
        if (argc < 1) return val_err();
        Value v = args[0].is_range
                      ? (wb_get_cell(ps->wb, args[0].range.start)
                             ? formula_eval_cell(ps->wb, wb_get_cell(ps->wb, args[0].range.start))
                             : val_empty())
                      : args[0].val;
        return v.type == VAL_NUM ? v : val_num(0.0);
    }
    if (strcasecmp(fname, "S") == 0) {
        if (argc < 1) return val_err();
        Value v = args[0].is_range
                      ? (wb_get_cell(ps->wb, args[0].range.start)
                             ? formula_eval_cell(ps->wb, wb_get_cell(ps->wb, args[0].range.start))
                             : val_empty())
                      : args[0].val;
        return v.type == VAL_STR ? v : val_str("");
    }
    if (strcasecmp(fname, "ROWS") == 0) {
        if (argc < 1) return val_err();
        if (args[0].is_range) return val_num((double)(args[0].range.end.row - args[0].range.start.row + 1));
        return val_num(1.0);
    }
    if (strcasecmp(fname, "COLS") == 0) {
        if (argc < 1) return val_err();
        if (args[0].is_range) return val_num((double)(args[0].range.end.col - args[0].range.start.col + 1));
        return val_num(1.0);
    }

    /* Math */
    if (strcasecmp(fname, "ABS") == 0)   { ARG_NUM(0, x); return val_num(fabs(x)); }
    if (strcasecmp(fname, "INT") == 0)   { ARG_NUM(0, x); return val_num(trunc(x)); }
    if (strcasecmp(fname, "SQRT") == 0)  { ARG_NUM(0, x); return x < 0 ? val_err() : val_num(sqrt(x)); }
    if (strcasecmp(fname, "EXP") == 0)   { ARG_NUM(0, x); return val_num(exp(x)); }
    if (strcasecmp(fname, "LN") == 0)    { ARG_NUM(0, x); return x <= 0 ? val_err() : val_num(log(x)); }
    if (strcasecmp(fname, "LOG") == 0)   { ARG_NUM(0, x); return x <= 0 ? val_err() : val_num(log10(x)); }
    if (strcasecmp(fname, "SIN") == 0)   { ARG_NUM(0, x); return val_num(sin(x)); }
    if (strcasecmp(fname, "COS") == 0)   { ARG_NUM(0, x); return val_num(cos(x)); }
    if (strcasecmp(fname, "TAN") == 0)   { ARG_NUM(0, x); return val_num(tan(x)); }
    if (strcasecmp(fname, "ASIN") == 0)  { ARG_NUM(0, x); return (x < -1 || x > 1) ? val_err() : val_num(asin(x)); }
    if (strcasecmp(fname, "ACOS") == 0)  { ARG_NUM(0, x); return (x < -1 || x > 1) ? val_err() : val_num(acos(x)); }
    if (strcasecmp(fname, "ATAN") == 0)  { ARG_NUM(0, x); return val_num(atan(x)); }
    if (strcasecmp(fname, "ATAN2") == 0) { ARG_NUM(0, x); ARG_NUM(1, y); return (x == 0 && y == 0) ? val_err() : val_num(atan2(y, x)); }
    if (strcasecmp(fname, "MOD") == 0) {
        ARG_NUM(0, x); ARG_NUM(1, y);
        if (y == 0.0) return val_err();
        double m = fmod(x, y);
        if ((m < 0 && y > 0) || (m > 0 && y < 0)) m += y;
        return val_num(m);
    }
    if (strcasecmp(fname, "ROUND") == 0) {
        ARG_NUM(0, x); ARG_NUM(1, n);
        double f = pow(10.0, floor(n));
        return val_num(round(x * f) / f);
    }

    /* Financial */
    if (strcasecmp(fname, "PMT") == 0) {
        ARG_NUM(0, prin); ARG_NUM(1, rate); ARG_NUM(2, term);
        if (term <= 0) return val_err();
        if (fabs(rate) < 1e-12) return val_num(prin / term);
        return val_num(prin * rate / (1.0 - pow(1.0 + rate, -term)));
    }
    if (strcasecmp(fname, "PV") == 0) {
        ARG_NUM(0, pmt); ARG_NUM(1, rate); ARG_NUM(2, term);
        if (fabs(rate) < 1e-12) return val_num(pmt * term);
        return val_num(pmt * (1.0 - pow(1.0 + rate, -term)) / rate);
    }
    if (strcasecmp(fname, "FV") == 0) {
        ARG_NUM(0, pmt); ARG_NUM(1, rate); ARG_NUM(2, term);
        if (fabs(rate) < 1e-12) return val_num(pmt * term);
        return val_num(pmt * (pow(1.0 + rate, term) - 1.0) / rate);
    }
    if (strcasecmp(fname, "RATE") == 0) {
        ARG_NUM(0, fv); ARG_NUM(1, pv); ARG_NUM(2, term);
        if (pv <= 0 || fv <= 0 || term <= 0) return val_err();
        return val_num(pow(fv / pv, 1.0 / term) - 1.0);
    }
    if (strcasecmp(fname, "TERM") == 0) {
        ARG_NUM(0, pmt); ARG_NUM(1, rate); ARG_NUM(2, fv);
        if (pmt <= 0 || rate <= 0) return val_err();
        return val_num(log(1.0 + fv * rate / pmt) / log(1.0 + rate));
    }
    if (strcasecmp(fname, "CTERM") == 0) {
        ARG_NUM(0, rate); ARG_NUM(1, fv); ARG_NUM(2, pv);
        if (rate <= 0 || fv <= 0 || pv <= 0) return val_err();
        return val_num(log(fv / pv) / log(1.0 + rate));
    }
    if (strcasecmp(fname, "SLN") == 0) {
        ARG_NUM(0, cost); ARG_NUM(1, salv); ARG_NUM(2, life);
        return life <= 0 ? val_err() : val_num((cost - salv) / life);
    }
    if (strcasecmp(fname, "SYD") == 0) {
        ARG_NUM(0, cost); ARG_NUM(1, salv); ARG_NUM(2, life); ARG_NUM(3, per);
        if (life <= 0 || per < 1 || per > life) return val_err();
        return val_num((cost - salv) * (life - per + 1.0) / (life * (life + 1.0) / 2.0));
    }
    if (strcasecmp(fname, "DDB") == 0) {
        ARG_NUM(0, cost); ARG_NUM(1, salv); ARG_NUM(2, life); ARG_NUM(3, per);
        if (life <= 0 || per < 1 || per > life) return val_err();
        double book = cost, dep = 0.0;
        for (int p = 1; p <= (int)per; p++) {
            dep = book * 2.0 / life;
            if (book - dep < salv) dep = book - salv;
            if (dep < 0) dep = 0;
            book -= dep;
        }
        return val_num(dep);
    }
    if (strcasecmp(fname, "NPV") == 0) {
        ARG_NUM(0, rate);
        if (argc < 2) return val_err();
        NumList nl = {0};
        collect_arg(ps, &args[1], &nl);
        double npv = 0.0;
        for (size_t i = 0; i < nl.count; i++) {
            npv += nl.nums[i] / pow(1.0 + rate, (double)(i + 1));
        }
        bool err = nl.has_err;
        free(nl.nums);
        return err ? val_err() : val_num(npv);
    }
    if (strcasecmp(fname, "IRR") == 0) {
        ARG_NUM(0, guess);
        if (argc < 2) return val_err();
        NumList nl = {0};
        collect_arg(ps, &args[1], &nl);
        if (nl.has_err || nl.count < 2) { free(nl.nums); return val_err(); }
        double r = guess;
        for (int iter = 0; iter < 100; iter++) {
            double f = 0.0, df = 0.0;
            for (size_t i = 0; i < nl.count; i++) {
                double denom = pow(1.0 + r, (double)i);
                f += nl.nums[i] / denom;
                if (i > 0) df -= (double)i * nl.nums[i] / (denom * (1.0 + r));
            }
            if (fabs(df) < 1e-12) break;
            double nr = r - f / df;
            if (fabs(nr - r) < 1e-9) { r = nr; break; }
            r = nr;
        }
        free(nl.nums);
        return isnan(r) || isinf(r) ? val_err() : val_num(r);
    }

    /* Lookup */
    if (strcasecmp(fname, "CHOOSE") == 0) {
        ARG_NUM(0, idx);
        int i = (int)floor(idx);
        if (i < 0 || i + 1 >= argc) return val_err();
        return args[i + 1].val;
    }
    if (strcasecmp(fname, "INDEX") == 0) {
        if (argc < 3 || !args[0].is_range) return val_err();
        ARG_NUM(1, c_off); ARG_NUM(2, r_off);
        int sh_off = 0;
        if (argc >= 4) { ARG_NUM(3, s_off); sh_off = (int)s_off; }
        CellRange rng = args[0].range;
        CellAddr a = { rng.start.sheet + sh_off, rng.start.col + (int)c_off, rng.start.row + (int)r_off };
        if (a.sheet > rng.end.sheet || a.col > rng.end.col || a.row > rng.end.row ||
            a.sheet < rng.start.sheet || a.col < rng.start.col || a.row < rng.start.row) {
            return val_err();
        }
        Cell *c = wb_get_cell(ps->wb, a);
        return c ? formula_eval_cell(ps->wb, c) : val_empty();
    }
    if (strcasecmp(fname, "VLOOKUP") == 0) {
        if (argc < 3 || !args[1].is_range) return val_err();
        Value key = args[0].val;
        if (val_is_err(key)) return key;
        ARG_NUM(2, col_off_d);
        int col_off = (int)col_off_d;
        CellRange rng = args[1].range;
        int target_col = rng.start.col + col_off;
        if (target_col < rng.start.col || target_col > rng.end.col) return val_err();
        int match_row = -1;
        for (int row = rng.start.row; row <= rng.end.row; row++) {
            Cell *c = wb_get_cell(ps->wb, (CellAddr){rng.start.sheet, rng.start.col, row});
            Value v = c ? formula_eval_cell(ps->wb, c) : val_empty();
            if (key.type == VAL_STR && v.type == VAL_STR) {
                if (strcasecmp(key.str, v.str) == 0) { match_row = row; break; }
            } else if (key.type == VAL_NUM && v.type == VAL_NUM) {
                if (v.num <= key.num) match_row = row;
                else break;
            }
        }
        if (match_row < 0) return val_err();
        Cell *out = wb_get_cell(ps->wb, (CellAddr){rng.start.sheet, target_col, match_row});
        return out ? formula_eval_cell(ps->wb, out) : val_empty();
    }
    if (strcasecmp(fname, "HLOOKUP") == 0) {
        if (argc < 3 || !args[1].is_range) return val_err();
        Value key = args[0].val;
        if (val_is_err(key)) return key;
        ARG_NUM(2, row_off_d);
        int row_off = (int)row_off_d;
        CellRange rng = args[1].range;
        int target_row = rng.start.row + row_off;
        if (target_row < rng.start.row || target_row > rng.end.row) return val_err();
        int match_col = -1;
        for (int col = rng.start.col; col <= rng.end.col; col++) {
            Cell *c = wb_get_cell(ps->wb, (CellAddr){rng.start.sheet, col, rng.start.row});
            Value v = c ? formula_eval_cell(ps->wb, c) : val_empty();
            if (key.type == VAL_STR && v.type == VAL_STR) {
                if (strcasecmp(key.str, v.str) == 0) { match_col = col; break; }
            } else if (key.type == VAL_NUM && v.type == VAL_NUM) {
                if (v.num <= key.num) match_col = col;
                else break;
            }
        }
        if (match_col < 0) return val_err();
        Cell *out = wb_get_cell(ps->wb, (CellAddr){rng.start.sheet, match_col, target_row});
        return out ? formula_eval_cell(ps->wb, out) : val_empty();
    }

    /* String functions */
    if (strcasecmp(fname, "LENGTH") == 0) { ARG_STR(0, s); return val_num((double)strlen(s)); }
    if (strcasecmp(fname, "LEFT") == 0) {
        ARG_STR(0, s); ARG_NUM(1, n);
        int len = (int)n; if (len < 0) return val_err();
        char buf[MAX_STR_LEN];
        snprintf(buf, sizeof(buf), "%.*s", len, s);
        return val_str(buf);
    }
    if (strcasecmp(fname, "RIGHT") == 0) {
        ARG_STR(0, s); ARG_NUM(1, n);
        int len = (int)n; if (len < 0) return val_err();
        int slen = (int)strlen(s);
        int start = slen > len ? slen - len : 0;
        return val_str(s + start);
    }
    if (strcasecmp(fname, "MID") == 0) {
        ARG_STR(0, s); ARG_NUM(1, st); ARG_NUM(2, n);
        int start = (int)st, len = (int)n;
        if (start < 0 || len < 0) return val_err();
        int slen = (int)strlen(s);
        if (start >= slen) return val_str("");
        char buf[MAX_STR_LEN];
        snprintf(buf, sizeof(buf), "%.*s", len, s + start);
        return val_str(buf);
    }
    if (strcasecmp(fname, "UPPER") == 0) {
        ARG_STR(0, s);
        char buf[MAX_STR_LEN];
        size_t i = 0;
        for (; s[i] && i + 1 < sizeof(buf); i++) buf[i] = (char)toupper((unsigned char)s[i]);
        buf[i] = '\0';
        return val_str(buf);
    }
    if (strcasecmp(fname, "LOWER") == 0) {
        ARG_STR(0, s);
        char buf[MAX_STR_LEN];
        size_t i = 0;
        for (; s[i] && i + 1 < sizeof(buf); i++) buf[i] = (char)tolower((unsigned char)s[i]);
        buf[i] = '\0';
        return val_str(buf);
    }
    if (strcasecmp(fname, "PROPER") == 0) {
        ARG_STR(0, s);
        char buf[MAX_STR_LEN];
        bool cap = true;
        size_t i = 0;
        for (; s[i] && i + 1 < sizeof(buf); i++) {
            if (isalpha((unsigned char)s[i])) {
                buf[i] = cap ? (char)toupper((unsigned char)s[i]) : (char)tolower((unsigned char)s[i]);
                cap = false;
            } else {
                buf[i] = s[i];
                cap = true;
            }
        }
        buf[i] = '\0';
        return val_str(buf);
    }
    if (strcasecmp(fname, "TRIM") == 0) {
        ARG_STR(0, s);
        char buf[MAX_STR_LEN];
        while (*s == ' ') s++;
        size_t out = 0;
        bool prev_sp = false;
        while (*s && out + 1 < sizeof(buf)) {
            if (*s == ' ') {
                if (!prev_sp) buf[out++] = ' ';
                prev_sp = true;
            } else {
                buf[out++] = *s;
                prev_sp = false;
            }
            s++;
        }
        while (out > 0 && buf[out - 1] == ' ') out--;
        buf[out] = '\0';
        return val_str(buf);
    }
    if (strcasecmp(fname, "FIND") == 0) {
        ARG_STR(0, needle); ARG_STR(1, hay); ARG_NUM(2, st);
        int start = (int)st;
        if (start < 0 || start > (int)strlen(hay)) return val_err();
        const char *f = strstr(hay + start, needle);
        return f ? val_num((double)(f - hay)) : val_err();
    }
    if (strcasecmp(fname, "EXACT") == 0) {
        ARG_STR(0, a); ARG_STR(1, b);
        return val_num(strcmp(a, b) == 0 ? 1.0 : 0.0);
    }
    if (strcasecmp(fname, "REPEAT") == 0) {
        ARG_STR(0, s); ARG_NUM(1, n);
        int cnt = (int)n;
        if (cnt < 0) return val_err();
        char buf[MAX_STR_LEN] = "";
        size_t out = 0, slen = strlen(s);
        for (int i = 0; i < cnt && out + slen < sizeof(buf); i++) {
            memcpy(buf + out, s, slen);
            out += slen;
        }
        buf[out] = '\0';
        return val_str(buf);
    }
    if (strcasecmp(fname, "STRING") == 0) {
        ARG_NUM(0, x); ARG_NUM(1, dec);
        int d = (int)dec; if (d < 0 || d > 15) return val_err();
        char buf[MAX_STR_LEN];
        snprintf(buf, sizeof(buf), "%.*f", d, x);
        return val_str(buf);
    }
    if (strcasecmp(fname, "VALUE") == 0) {
        ARG_STR(0, s);
        char *end = NULL;
        double v = strtod(s, &end);
        if (end == s) return val_err();
        return val_num(v);
    }
    if (strcasecmp(fname, "CHAR") == 0 || strcasecmp(fname, "CHR") == 0) {
        ARG_NUM(0, x);
        int c = (int)x;
        if (c < 1 || c > 255) return val_err();
        char buf[2] = {(char)c, '\0'};
        return val_str(buf);
    }
    if (strcasecmp(fname, "CODE") == 0 || strcasecmp(fname, "ASCII") == 0) {
        ARG_STR(0, s);
        return val_num((double)(unsigned char)s[0]);
    }

    /* Date & Time */
    if (strcasecmp(fname, "DATE") == 0) {
        ARG_NUM(0, y); ARG_NUM(1, m); ARG_NUM(2, d);
        double s = lotus_date_serial((int)y, (int)m, (int)d);
        return s < 0 ? val_err() : val_num(s);
    }
    if (strcasecmp(fname, "YEAR") == 0) {
        ARG_NUM(0, s);
        int y, m, d;
        lotus_serial_to_ymd((int)floor(s), &y, &m, &d);
        return val_num((double)(y - 1900)); /* Lotus @YEAR returns year - 1900 */
    }
    if (strcasecmp(fname, "MONTH") == 0) {
        ARG_NUM(0, s);
        int y, m, d;
        lotus_serial_to_ymd((int)floor(s), &y, &m, &d);
        return val_num((double)m);
    }
    if (strcasecmp(fname, "DAY") == 0) {
        ARG_NUM(0, s);
        int y, m, d;
        lotus_serial_to_ymd((int)floor(s), &y, &m, &d);
        return val_num((double)d);
    }
    if (strcasecmp(fname, "WEEKDAY") == 0) {
        ARG_NUM(0, s);
        int w = ((int)floor(s) + 6) % 7; /* 0=Sun..6=Sat */
        return val_num((double)w);
    }
    if (strcasecmp(fname, "TIME") == 0) {
        ARG_NUM(0, h); ARG_NUM(1, m); ARG_NUM(2, sec);
        if (h < 0 || h > 23 || m < 0 || m > 59 || sec < 0 || sec > 59) return val_err();
        return val_num((h * 3600.0 + m * 60.0 + sec) / 86400.0);
    }
    if (strcasecmp(fname, "HOUR") == 0) {
        ARG_NUM(0, t);
        double f = t - floor(t);
        return val_num((double)(((int)llround(f * 86400.0) / 3600) % 24));
    }
    if (strcasecmp(fname, "MINUTE") == 0) {
        ARG_NUM(0, t);
        double f = t - floor(t);
        return val_num((double)(((int)llround(f * 86400.0) / 60) % 60));
    }
    if (strcasecmp(fname, "SECOND") == 0) {
        ARG_NUM(0, t);
        double f = t - floor(t);
        return val_num((double)((int)llround(f * 86400.0) % 60));
    }
    if (strcasecmp(fname, "D360") == 0) {
        ARG_NUM(0, s1); ARG_NUM(1, s2);
        int y1, m1, d1, y2, m2, d2;
        lotus_serial_to_ymd((int)floor(s1), &y1, &m1, &d1);
        lotus_serial_to_ymd((int)floor(s2), &y2, &m2, &d2);
        if (d1 == 31) d1 = 30;
        if (d2 == 31 && d1 >= 30) d2 = 30;
        return val_num((double)((y2 - y1) * 360 + (m2 - m1) * 30 + (d2 - d1)));
    }

    #undef ARG_NUM
    #undef ARG_STR
    return val_err();
}

static Value parse_primary(Parser *ps) {
    skip_ws(ps);
    if (!*ps->p) return val_err();

    /* Parenthesized expression */
    if (*ps->p == '(') {
        ps->p++;
        Value v = parse_or(ps);
        skip_ws(ps);
        if (*ps->p == ')') ps->p++;
        else return val_err();
        return v;
    }

    /* String literal */
    if (*ps->p == '"') {
        ps->p++;
        char buf[MAX_STR_LEN];
        size_t i = 0;
        while (*ps->p && *ps->p != '"') {
            if (i + 1 < sizeof(buf)) buf[i++] = *ps->p;
            ps->p++;
        }
        buf[i] = '\0';
        if (*ps->p == '"') ps->p++;
        return val_str(buf);
    }

    /* @function */
    if (*ps->p == '@') {
        ps->p++;
        char fname[64];
        size_t flen = 0;
        while (*ps->p && (isalnum((unsigned char)*ps->p) || *ps->p == '_') && flen + 1 < sizeof(fname)) {
            fname[flen++] = *ps->p++;
        }
        fname[flen] = '\0';
        skip_ws(ps);

        ArgVal args[32];
        int argc = 0;
        if (*ps->p == '(') {
            ps->p++;
            skip_ws(ps);
            if (*ps->p != ')') {
                while (*ps->p && argc < 32) {
                    args[argc++] = parse_arg(ps);
                    skip_ws(ps);
                    if (*ps->p == ',') { ps->p++; skip_ws(ps); }
                    else break;
                }
            }
            if (*ps->p == ')') ps->p++;
            else return val_err();
        }
        return eval_at_function(ps, fname, args, argc);
    }

    /* Number */
    if (isdigit((unsigned char)*ps->p) || (*ps->p == '.' && isdigit((unsigned char)ps->p[1]))) {
        char *end = NULL;
        double v = strtod(ps->p, &end);
        ps->p = end;
        return val_num(v);
    }

    /* Cell reference */
    CellAddr a;
    size_t consumed = 0;
    if (parse_addr(ps->p, ps->ctx.sheet, &a, &consumed)) {
        ps->p += consumed;
        Cell *c = wb_get_cell(ps->wb, a);
        if (!c) return val_empty();
        return formula_eval_cell(ps->wb, c);
    }

    /* Named range (single cell or first cell of range) */
    if (isalpha((unsigned char)*ps->p) || *ps->p == '_') {
        char nm[32];
        size_t nlen = 0;
        while (*ps->p && (isalnum((unsigned char)*ps->p) || *ps->p == '_') && nlen + 1 < sizeof(nm)) {
            nm[nlen++] = *ps->p++;
        }
        nm[nlen] = '\0';
        const NamedRange *nr = wb_find_name(ps->wb, nm);
        if (nr) {
            Cell *c = wb_get_cell(ps->wb, nr->range.start);
            return c ? formula_eval_cell(ps->wb, c) : val_empty();
        }
        return val_err();
    }

    return val_err();
}

static Value parse_unary(Parser *ps) {
    skip_ws(ps);
    if (*ps->p == '+') { ps->p++; return parse_unary(ps); }
    if (*ps->p == '-') {
        ps->p++;
        Value v = parse_unary(ps);
        if (val_is_err(v)) return v;
        bool ok = false; double x = to_num(v, &ok);
        return ok ? val_num(-x) : val_err();
    }
    if (strncasecmp(ps->p, "#NOT#", 5) == 0) {
        ps->p += 5;
        Value v = parse_unary(ps);
        if (val_is_err(v)) return v;
        bool ok = false; double x = to_num(v, &ok);
        return ok ? val_num(x == 0.0 ? 1.0 : 0.0) : val_err();
    }
    return parse_primary(ps);
}

static Value parse_power(Parser *ps) {
    Value left = parse_unary(ps);
    skip_ws(ps);
    if (*ps->p == '^') {
        ps->p++;
        Value right = parse_power(ps); /* right-associative */
        if (val_is_err(left) || val_is_err(right)) return propagate_err(left, right);
        bool ok1, ok2;
        double a = to_num(left, &ok1), b = to_num(right, &ok2);
        if (!ok1 || !ok2) return val_err();
        double r = pow(a, b);
        return (isnan(r) || isinf(r)) ? val_err() : val_num(r);
    }
    return left;
}

static Value parse_mul(Parser *ps) {
    Value left = parse_power(ps);
    while (1) {
        skip_ws(ps);
        char op = *ps->p;
        if (op != '*' && op != '/') break;
        ps->p++;
        Value right = parse_power(ps);
        if (val_is_err(left) || val_is_err(right)) { left = propagate_err(left, right); continue; }
        bool ok1, ok2;
        double a = to_num(left, &ok1), b = to_num(right, &ok2);
        if (!ok1 || !ok2) { left = val_err(); continue; }
        if (op == '*') left = val_num(a * b);
        else left = (fabs(b) == 0.0) ? val_err() : val_num(a / b);
    }
    return left;
}

static Value parse_add(Parser *ps) {
    Value left = parse_mul(ps);
    while (1) {
        skip_ws(ps);
        char op = *ps->p;
        if (op != '+' && op != '-' && op != '&') break;
        ps->p++;
        Value right = parse_mul(ps);
        if (val_is_err(left) || val_is_err(right)) { left = propagate_err(left, right); continue; }
        if (op == '&') {
            char buf[MAX_STR_LEN];
            const char *s1 = (left.type == VAL_STR) ? left.str : "";
            const char *s2 = (right.type == VAL_STR) ? right.str : "";
            snprintf(buf, sizeof(buf), "%s%s", s1, s2);
            left = val_str(buf);
        } else {
            bool ok1, ok2;
            double a = to_num(left, &ok1), b = to_num(right, &ok2);
            if (!ok1 || !ok2) { left = val_err(); continue; }
            left = val_num(op == '+' ? a + b : a - b);
        }
    }
    return left;
}

static Value parse_cmp(Parser *ps) {
    Value left = parse_add(ps);
    while (1) {
        skip_ws(ps);
        int op = 0; /* 1:= 2:<> 3:< 4:<= 5:> 6:>= */
        if (ps->p[0] == '<' && ps->p[1] == '>')      { op = 2; ps->p += 2; }
        else if (ps->p[0] == '<' && ps->p[1] == '=') { op = 4; ps->p += 2; }
        else if (ps->p[0] == '>' && ps->p[1] == '=') { op = 6; ps->p += 2; }
        else if (ps->p[0] == '=')                    { op = 1; ps->p += 1; }
        else if (ps->p[0] == '<')                    { op = 3; ps->p += 1; }
        else if (ps->p[0] == '>')                    { op = 5; ps->p += 1; }
        else break;

        Value right = parse_add(ps);
        if (val_is_err(left) || val_is_err(right)) { left = propagate_err(left, right); continue; }
        int c = 0;
        if (left.type == VAL_STR && right.type == VAL_STR) {
            c = strcasecmp(left.str, right.str);
        } else {
            bool ok1, ok2;
            double a = to_num(left, &ok1), b = to_num(right, &ok2);
            if (!ok1 || !ok2) { left = val_err(); continue; }
            c = (fabs(a - b) < 1e-12) ? 0 : (a < b ? -1 : 1);
        }
        bool res = false;
        switch (op) {
            case 1: res = (c == 0); break;
            case 2: res = (c != 0); break;
            case 3: res = (c <  0); break;
            case 4: res = (c <= 0); break;
            case 5: res = (c >  0); break;
            case 6: res = (c >= 0); break;
        }
        left = val_num(res ? 1.0 : 0.0);
    }
    return left;
}

static Value parse_and(Parser *ps) {
    Value left = parse_cmp(ps);
    while (1) {
        skip_ws(ps);
        if (strncasecmp(ps->p, "#AND#", 5) != 0) break;
        ps->p += 5;
        Value right = parse_cmp(ps);
        if (val_is_err(left) || val_is_err(right)) { left = propagate_err(left, right); continue; }
        bool ok1, ok2;
        double a = to_num(left, &ok1), b = to_num(right, &ok2);
        left = (ok1 && ok2) ? val_num((a != 0.0 && b != 0.0) ? 1.0 : 0.0) : val_err();
    }
    return left;
}

static Value parse_or(Parser *ps) {
    Value left = parse_and(ps);
    while (1) {
        skip_ws(ps);
        if (strncasecmp(ps->p, "#OR#", 4) != 0) break;
        ps->p += 4;
        Value right = parse_and(ps);
        if (val_is_err(left) || val_is_err(right)) { left = propagate_err(left, right); continue; }
        bool ok1, ok2;
        double a = to_num(left, &ok1), b = to_num(right, &ok2);
        left = (ok1 && ok2) ? val_num((a != 0.0 || b != 0.0) ? 1.0 : 0.0) : val_err();
    }
    return left;
}

Value formula_eval_expr(Workbook *wb, CellAddr ctx, const char *expr) {
    if (!expr || !*expr) return val_empty();
    const char *p = expr;
    while (*p && isspace((unsigned char)*p)) p++;
    /* Allow modern '=' prefix as well as authentic Lotus '+'/'@'/'(' */
    if (*p == '=') p++;
    Parser ps = { wb, ctx, p };
    Value v = parse_or(&ps);
    skip_ws(&ps);
    if (*ps.p != '\0') return val_err();
    return v;
}

Value formula_eval_cell(Workbook *wb, Cell *c) {
    if (!c) return val_empty();
    if (c->type != CELL_FORMULA) return c->val;
    if (c->eval_state == 2) return c->val;
    if (c->eval_state == 1) {
        /* Circular reference detected */
        wb->has_circ = true;
        return c->val.type == VAL_EMPTY ? val_num(0.0) : c->val;
    }
    c->eval_state = 1;
    c->val = formula_eval_expr(wb, c->addr, c->raw);
    c->eval_state = 2;
    return c->val;
}

void wb_recalc(Workbook *wb) {
    if (!wb) return;
    wb->has_circ = false;
    wb->needs_recalc = false;
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        for (Cell *c = wb->buckets[i]; c; c = c->next) {
            c->eval_state = 0;
        }
    }
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        for (Cell *c = wb->buckets[i]; c; c = c->next) {
            if (c->type == CELL_FORMULA && c->eval_state == 0) {
                formula_eval_cell(wb, c);
            }
        }
    }
}
