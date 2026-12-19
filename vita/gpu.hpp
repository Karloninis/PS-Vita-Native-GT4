#pragma once

#include "gs/vita_gs.hpp"

#include <cstdio>
#include <string>

namespace gpu {

void *shared_memory(unsigned bytes);
void *video_memory(std::uint32_t bytes);

enum class Shaders { Ready, NoCompiler, Failed };
Shaders make_shaders(const char *folder);
const std::string &shader_report();
void dump_shaders(std::FILE *f);

void draw(const ps2::gs::vita::Frame &frame);

}
