#ifndef LOTUS_FORMULA_H
#define LOTUS_FORMULA_H

#include "sheet.h"

/* Evaluate a single cell (recursively evaluating dependencies with cycle detection) */
Value formula_eval_cell(Workbook *wb, Cell *c);

/* Evaluate an arbitrary expression string in the context of (sheet, col, row) */
Value formula_eval_expr(Workbook *wb, CellAddr ctx, const char *expr);

/* Check if input string should be parsed as a number, formula, or label */
bool looks_like_formula(const char *s);
bool looks_like_number(const char *s, double *out);

#endif
