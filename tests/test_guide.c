#include "api.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
int main(void) {
    // 2026-12-10T06:47:26.48Z = 1796885246.48
    double t = api_parse_time("2026-12-10T06:47:26.480000Z");
    printf("%.2f\n", t); assert(fabs(t - 1796885246.48) < 0.01);
    assert(fabs(api_parse_time("1970-01-01T00:00:00Z")) < 1e-6);
    assert(fabs(api_parse_time("2026-12-10T08:47:26+02:00") - 1796885246.0) < 0.01);
    Channel ch[2] = {{"yr-1975", 1, "YR-1975", "Wrestling in 1975", "eras"}, {"njpw", 30, "NJPW", "New Japan", "promotions"}};
    const char *js = "{\"server_time\":\"2026-12-10T06:59:11Z\",\"window_start\":\"2026-12-10T06:30:00Z\",\"window_end\":\"2026-12-10T09:30:00Z\",\"rows\":["
        "{\"channel\":{\"id\":\"njpw\"},\"slots\":[{\"program\":{\"title\":\"A\",\"episode\":\"E1\"},\"start\":\"2026-12-10T06:47:26.48Z\",\"end\":\"2026-12-10T07:22:16.09Z\"},"
        "{\"program\":{\"title\":\"B\"},\"start\":\"2026-12-10T07:22:16.09Z\",\"end\":\"2026-12-10T07:44:38.92Z\"}]},"
        "{\"channel\":{\"id\":\"unknown\"},\"slots\":[]}]}";
    Guide g;
    assert(api_parse_guide(js, ch, 2, &g) == 0);
    assert(g.nrows == 2 && g.rows[0].nslots == 0 && g.rows[1].nslots == 2);
    assert(g.rows[1].slots[0].end - g.rows[1].slots[0].start > 2089 && g.rows[1].slots[0].end - g.rows[1].slots[0].start < 2090);
    assert(g.window_end - g.window_start == 3 * 3600);
    api_free_guide(&g);
    puts("guide tests passed");
    return 0;
}
