#include "fileio.h"
#include "formula.h"
#include "graph.h"
#include "sheet.h"
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dump_workbook(Workbook *wb) {
    wb_recalc(wb);
    printf("Workbook: %s (sheets=%d, cells=%zu, names=%d)\n",
           wb->filename[0] ? wb->filename : "(memory)",
           wb->sheet_count, wb->cell_count, wb->name_count);

    for (int s = 0; s < wb->sheet_count; s++) {
        int max_r = -1, max_c = -1;
        for (int i = 0; i < CELL_HASH_SIZE; i++) {
            for (Cell *c = wb->buckets[i]; c; c = c->next) {
                if (c->addr.sheet == s) {
                    if (c->addr.row > max_r) max_r = c->addr.row;
                    if (c->addr.col > max_c) max_c = c->addr.col;
                }
            }
        }
        if (max_r < 0) continue;
        printf("--- Sheet %c ---\n", (char)('A' + s));
        for (int r = 0; r <= max_r; r++) {
            for (int col = 0; col <= max_c; col++) {
                Cell *c = wb_get_cell(wb, (CellAddr){s, col, r});
                if (!c) continue;
                char addr[16];
                addr_to_str(c->addr, true, addr, sizeof(addr));
                if (c->val.type == VAL_NUM) {
                    printf("  %-8s = %.15g  (raw: %s)\n", addr, c->val.num, c->raw);
                } else if (c->val.type == VAL_STR) {
                    printf("  %-8s = \"%s\"\n", addr, c->val.str);
                } else if (c->val.type == VAL_ERR) {
                    printf("  %-8s = ERR  (raw: %s)\n", addr, c->raw);
                } else if (c->val.type == VAL_NA) {
                    printf("  %-8s = NA\n", addr);
                }
            }
        }
    }
}

int main(int argc, char **argv) {
    bool dump_mode = false;
    const char *load_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            printf("123-mac (Lotus 1-2-3 Release 3 Native ARM64 / Apple Clang LLVM + ncurses + ttydraw)\n");
            return 0;
        } else if (strcmp(argv[i], "--dump") == 0) {
            dump_mode = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: %s [--dump] [file.wk3|file.wk1|file.csv]\n", argv[0]);
            return 0;
        } else {
            load_path = argv[i];
        }
    }

    Workbook *wb = wb_create();
    if (!wb) {
        fprintf(stderr, "Out of memory\n");
        return 1;
    }

    if (load_path) {
        char err[256] = "";
        if (!fileio_load(wb, load_path, err, sizeof(err))) {
            fprintf(stderr, "Error: %s\n", err);
            wb_destroy(wb);
            return 1;
        }
    }

    int rc = 0;
    if (dump_mode) {
        dump_workbook(wb);
    } else {
        rc = ui_run(wb);
    }

    wb_destroy(wb);
    return rc;
}
