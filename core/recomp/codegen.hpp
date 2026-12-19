#pragma once

#include "analysis.hpp"
#include "elf.hpp"
#include "snr2.hpp"

#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace recomp {

struct CodegenOptions {
    std::string output;
    std::uint32_t unit_bits = 14;
    std::set<std::uint32_t> probes;
};

struct Translation {
    const Image *image{};
    Program *program{};
    const Links *links{};
    std::string prefix;
    bool relocatable{};
    std::string name;
    std::uint32_t size{};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> checks;
    bool fixed_module{};
    std::uint32_t fixed_base{};
    bool template_module{};
    struct Piece {
        std::uint32_t offset, words;
        std::uint64_t hash;
    };
    std::vector<Piece> pieces{};
    std::pair<std::uint32_t, std::uint32_t> area{};
    bool executable{};
};

inline constexpr std::uint32_t kTemplateBase = 0x08000000u;

void generate(const std::vector<Translation> &translations, const CodegenOptions &options);

}
