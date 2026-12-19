#pragma once

#include <cstdio>

namespace console {

void fastest_clocks();
float measured_mhz();
void measure_memory();
void measure_sharing();
void report(std::FILE *f);

bool open_fourth_core(const char *folder);
bool emulated();
void tidy_up(const char *folder);
void close_fourth_core();

}
