#pragma once
void note(const char *format, ...) __attribute__((format(printf, 1, 2)));
double now_ms();
