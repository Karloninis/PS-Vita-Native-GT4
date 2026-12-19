#include <math.h>
#include <stdio.h>
#define HOST 1
#include "../ps2test/ps2test.h"
int main(void) {
    physics_reset();
    for (int i = 0; i < 1800; ++i) {
        physics_step(6, 1.0f / 60.0f);
        if (i < 12 || i % 120 == 0) printf("%4d pos %8.2f %6.2f %8.2f vel %7.2f %7.2f %7.2f up.y %5.2f ang %6.2f %6.2f %6.2f node %d gear %d susp %.2f %.2f\n", i, cars[0].pos.x, cars[0].pos.y, cars[0].pos.z,
            cars[0].vel.x, cars[0].vel.y, cars[0].vel.z, cars[0].up.y, cars[0].ang.x, cars[0].ang.y, cars[0].ang.z, cars[0].node, cars[0].gear, cars[0].susp[0], cars[0].susp[3]);
    }
    return 0;
}
