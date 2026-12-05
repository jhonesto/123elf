#include "fileio.h"
#include "formula.h"
#include "graph.h"
#include "sheet.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void assert_near(double a, double b, double eps, const char *msg) {
    if (fabs(a - b) > eps) {
        fprintf(stderr, "FAIL %s: got %.12g expected %.12g\n", msg, a, b);
        assert(0);
    }
}

static void test_formulas_and_3d(void) {
    Workbook *wb = wb_create();
    wb_set_input(wb, (CellAddr){0, 0, 0}, "10");
    wb_set_input(wb, (CellAddr){0, 0, 1}, "20");
    wb_set_input(wb, (CellAddr){0, 0, 2}, "30");
    wb_set_input(wb, (CellAddr){0, 0, 3}, "@SUM(A1..A3)");
    wb_set_input(wb, (CellAddr){0, 0, 4}, "@AVG(A1..A3)");
    wb_set_input(wb, (CellAddr){0, 0, 5}, "@IF(A4>50#AND#A1=10,100,0)");
    wb_set_input(wb, (CellAddr){0, 0, 6}, "@PMT(10000,0.01,12)");
    wb_set_input(wb, (CellAddr){0, 0, 7}, "@UPPER(\"lotus 1-2-3\")");

    /* Sheet B referencing Sheet A (3D!) */
    wb_set_input(wb, (CellAddr){1, 0, 0}, "+A:A4*2");
    wb_set_input(wb, (CellAddr){1, 0, 1}, "@SUM(A:A1..B:A1)");

    wb_recalc(wb);
    assert_near(wb_get_cell(wb, (CellAddr){0, 0, 3})->val.num, 60.0, 1e-9, "@SUM");
    assert_near(wb_get_cell(wb, (CellAddr){0, 0, 4})->val.num, 20.0, 1e-9, "@AVG");
    assert_near(wb_get_cell(wb, (CellAddr){0, 0, 5})->val.num, 100.0, 1e-9, "@IF #AND#");
    assert_near(wb_get_cell(wb, (CellAddr){0, 0, 6})->val.num, 888.48788678, 1e-4, "@PMT");
    assert(strcmp(wb_get_cell(wb, (CellAddr){0, 0, 7})->val.str, "LOTUS 1-2-3") == 0);
    assert_near(wb_get_cell(wb, (CellAddr){1, 0, 0})->val.num, 120.0, 1e-9, "3D ref A:A4*2");
    assert_near(wb_get_cell(wb, (CellAddr){1, 0, 1})->val.num, 130.0, 1e-9, "3D @SUM A:A1..B:A1");

    /* Copy with relative/absolute reference rewriting */
    wb_set_input(wb, (CellAddr){0, 1, 0}, "+$A$1+A2");
    wb_copy_range(wb, (CellRange){{0, 1, 0}, {0, 1, 0}}, (CellAddr){0, 1, 1});
    assert(strcmp(wb_get_cell(wb, (CellAddr){0, 1, 1})->raw, "+$A$1+A3") == 0);
    assert_near(wb_get_cell(wb, (CellAddr){0, 1, 1})->val.num, 40.0, 1e-9, "Copy $A$1+A3");

    /* Circularity detection */
    wb_set_input(wb, (CellAddr){0, 3, 0}, "+D2");
    wb_set_input(wb, (CellAddr){0, 3, 1}, "+D1");
    assert(wb->has_circ == true);

    /* Undo */
    wb_push_undo(wb);
    wb_set_input(wb, (CellAddr){0, 0, 0}, "999");
    assert_near(wb_get_cell(wb, (CellAddr){0, 0, 3})->val.num, 1049.0, 1e-9, "Before undo");
    assert(wb_undo(wb));
    assert_near(wb_get_cell(wb, (CellAddr){0, 0, 3})->val.num, 60.0, 1e-9, "After undo");

    wb_destroy(wb);
    printf("PASS: test_formulas_and_3d\n");
}

static void test_x87_and_real_wk3_wk1(void) {
    /* Round-trip 80-bit x87 float */
    double vals[] = {0.0, 1.0, -42.5, 3150.0, 69000.0, 123456.789012};
    for (size_t i = 0; i < sizeof(vals)/sizeof(vals[0]); i++) {
        uint8_t b[10];
        encode_x87_80(vals[i], b);
        double out = decode_x87_80(b, NULL, NULL);
        assert_near(out, vals[i], 1e-9, "x87 round-trip");
    }

    /* Real 1990 Lotus 1-2-3 R3 sample: INC10S.WK3 */
    Workbook *wb = wb_create();
    char err[256] = "";
    assert(fileio_load(wb, "../share/lotus/123.v10/smpfiles/INC10S.WK3", err, sizeof(err)));
    /* Row 4: Net Sales Q1=12000, Q2=19000 (SMALLNUM 0x263), Q3=16000, Q4=22000 (SMALLNUM 0x2c3), YTD=69000 */
    assert_near(wb_get_cell(wb, (CellAddr){0, 1, 4})->val.num, 12000.0, 1e-6, "INC10S Q1");
    assert_near(wb_get_cell(wb, (CellAddr){0, 2, 4})->val.num, 19000.0, 1e-6, "INC10S Q2 SMALLNUM");
    assert_near(wb_get_cell(wb, (CellAddr){0, 3, 4})->val.num, 16000.0, 1e-6, "INC10S Q3");
    assert_near(wb_get_cell(wb, (CellAddr){0, 4, 4})->val.num, 22000.0, 1e-6, "INC10S Q4 SMALLNUM");
    assert_near(wb_get_cell(wb, (CellAddr){0, 5, 4})->val.num, 69000.0, 1e-6, "INC10S YTD");
    assert_near(wb_get_cell(wb, (CellAddr){0, 5, 16})->val.num, 19700.0, 1e-6, "INC10S Op Income");

    /* Real 1990 Lotus 1-2-3 R3 sample: DBT13S.WK3 (scaled decimal 1.2) */
    assert(fileio_load(wb, "../share/lotus/123.v10/smpfiles/DBT13S.WK3", err, sizeof(err)));
    assert_near(wb_get_cell(wb, (CellAddr){0, 5, 4})->val.num, 1.2, 1e-6, "DBT13S YEARS_EMPLOYED 1.2");

    /* Real 1990 Lotus 1-2-3 R2 sample: consale.wk1 */
    assert(fileio_load(wb, "../share/lotus/123.v10/smpfiles/consale.wk1", err, sizeof(err)));
    assert(wb->cell_count > 100);

    /* Save and reload round-trip (.wk3 and .wk1) */
    wb_clear(wb);
    wb_set_input(wb, (CellAddr){0, 0, 0}, "'Quarterly Sales");
    wb_set_input(wb, (CellAddr){0, 1, 0}, "12345.67");
    wb_set_input(wb, (CellAddr){1, 0, 0}, "777");
    assert(fileio_save(wb, "build/roundtrip.wk3", err, sizeof(err)));
    Workbook *wb2 = wb_create();
    assert(fileio_load(wb2, "build/roundtrip.wk3", err, sizeof(err)));
    assert(strcmp(wb_get_cell(wb2, (CellAddr){0, 0, 0})->val.str, "Quarterly Sales") == 0);
    assert_near(wb_get_cell(wb2, (CellAddr){0, 1, 0})->val.num, 12345.67, 1e-6, "WK3 roundtrip float");
    assert_near(wb_get_cell(wb2, (CellAddr){1, 0, 0})->val.num, 777.0, 1e-6, "WK3 roundtrip 3D sheet B");

    assert(fileio_save(wb, "build/roundtrip.wk1", err, sizeof(err)));
    assert(fileio_load(wb2, "build/roundtrip.wk1", err, sizeof(err)));
    assert_near(wb_get_cell(wb2, (CellAddr){0, 1, 0})->val.num, 12345.67, 1e-6, "WK1 roundtrip float");

    wb_destroy(wb);
    wb_destroy(wb2);
    printf("PASS: test_x87_and_real_wk3_wk1\n");
}

static void test_ttydraw_graph(void) {
    Workbook *wb = wb_create();
    wb_set_input(wb, (CellAddr){0, 0, 0}, "'Q1");
    wb_set_input(wb, (CellAddr){0, 0, 1}, "'Q2");
    wb_set_input(wb, (CellAddr){0, 0, 2}, "'Q3");
    wb_set_input(wb, (CellAddr){0, 0, 3}, "'Q4");
    wb_set_input(wb, (CellAddr){0, 1, 0}, "120");
    wb_set_input(wb, (CellAddr){0, 1, 1}, "190");
    wb_set_input(wb, (CellAddr){0, 1, 2}, "160");
    wb_set_input(wb, (CellAddr){0, 1, 3}, "220");

    wb->graph.type = GRAPH_BAR;
    wb->graph.has_x = true;
    wb->graph.x_range = (CellRange){{0, 0, 0}, {0, 0, 3}};
    wb->graph.has_series[0] = true;
    wb->graph.series[0] = (CellRange){{0, 1, 0}, {0, 1, 3}};
    snprintf(wb->graph.title1, sizeof(wb->graph.title1), "Quarterly Revenue");

    char ascii[4096];
    graph_render_ascii(wb, 60, 16, ascii, sizeof(ascii));
    assert(strstr(ascii, "Quarterly Revenue") != NULL);
    assert(strchr(ascii, '#') != NULL);

    wb->graph.type = GRAPH_PIE;
    graph_render_ascii(wb, 60, 16, ascii, sizeof(ascii));
    assert(strchr(ascii, '%') != NULL);

    wb_destroy(wb);
    printf("PASS: test_ttydraw_graph\n");
}

int main(void) {
    test_formulas_and_3d();
    test_x87_and_real_wk3_wk1();
    test_ttydraw_graph();
    printf("ALL TESTS PASSED!\n");
    return 0;
}
