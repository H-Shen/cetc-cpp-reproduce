#pragma once

#include "graph.hpp"

#include <charconv>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <limits>
#include <ranges>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// Matrix Market coordinate input: one-based indices and field-dependent values.
inline Graph read_matrix_market(std::string const& path) {
    std::ifstream in(path);
    if (!in) {
        std::fprintf(stderr, "error: cannot open %s\n", path.c_str());
        std::exit(EXIT_FAILURE);
    }

    std::string line;
    if (!std::getline(in, line)) {
        std::fprintf(stderr, "error: %s is empty\n", path.c_str());
        std::exit(EXIT_FAILURE);
    }

    std::string field;
    bool had_banner = false;
    if (line.starts_with("%%MatrixMarket")) {
        had_banner = true;
        std::istringstream banner(line);
        std::string tag, object, format, symmetry;
        banner >> tag >> object >> format >> field >> symmetry;
        std::ranges::transform(format, format.begin(),
                               [](unsigned char ch) { return char(std::tolower(ch)); });
        std::ranges::transform(field, field.begin(),
                               [](unsigned char ch) { return char(std::tolower(ch)); });
        if (format != "coordinate") {
            std::fprintf(stderr, "error: only 'coordinate' format is supported (got '%s')\n",
                         format.c_str());
            std::exit(EXIT_FAILURE);
        }
    }

    int value_tokens = 0;
    if (field.empty() || field == "pattern") value_tokens = 0;
    else if (field == "real" || field == "double" || field == "integer") value_tokens = 1;
    else if (field == "complex") value_tokens = 2;
    else {
        std::fprintf(stderr, "error: unsupported Matrix Market field '%s'\n", field.c_str());
        std::exit(EXIT_FAILURE);
    }

    // Without a banner, the first line may already contain dimensions.
    if (had_banner || line.empty() || line[0] == '%') {
        do {
            if (!std::getline(in, line)) {
                std::fprintf(stderr, "error: %s has no size line\n", path.c_str());
                std::exit(EXIT_FAILURE);
            }
        } while (line.empty() || line[0] == '%');
    }

    // Reject signed or partially parsed dimensions.
    std::uint64_t size_field[3] = {0, 0, 0};
    {
        std::vector<std::string> parts;
        std::istringstream header(line);
        std::string token;
        while (header >> token) parts.push_back(token);
        if (parts.size() != 3) {
            std::fprintf(stderr, "error: size line has %zu fields, expected 3 ('%s')\n",
                         parts.size(), line.c_str());
            std::exit(EXIT_FAILURE);
        }
        for (std::size_t k = 0; k < 3; ++k) {
            const std::string& f = parts[k];
            const auto [ptr, ec] = std::from_chars(f.data(), f.data() + f.size(), size_field[k]);
            if (ec != std::errc{} || ptr != f.data() + f.size()) {
                std::fprintf(stderr,
                             "error: size line field %zu is not a non-negative integer: '%s'\n",
                             k + 1, f.c_str());
                std::exit(EXIT_FAILURE);
            }
        }
    }
    if (size_field[0] != size_field[1]) {
        std::fprintf(stderr, "error: matrix is not square (%llu x %llu)\n",
                     static_cast<unsigned long long>(size_field[0]),
                     static_cast<unsigned long long>(size_field[1]));
        std::exit(EXIT_FAILURE);
    }
    if (size_field[0] > std::numeric_limits<std::uint32_t>::max()) {
        std::fprintf(stderr, "error: %llu vertices exceeds the 32-bit vertex id limit\n",
                     static_cast<unsigned long long>(size_field[0]));
        std::exit(EXIT_FAILURE);
    }
    const std::uint32_t rows = static_cast<std::uint32_t>(size_field[0]);
    const std::uint64_t entries = size_field[2];

    // Parse by line to detect missing or extra fields.
    const std::size_t expected_fields = 2 + static_cast<std::size_t>(value_tokens);
    // Repeated coordinates are allowed; only allocation limits apply.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    if (entries > edges.max_size()) {
        std::fprintf(stderr, "error: %s declares %llu entries, beyond the %llu this build can hold\n",
                     path.c_str(), static_cast<unsigned long long>(entries),
                     static_cast<unsigned long long>(edges.max_size()));
        std::exit(EXIT_FAILURE);
    }
    try {
        edges.reserve(entries);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: cannot allocate for %llu entries: %s\n",
                     static_cast<unsigned long long>(entries), e.what());
        std::exit(EXIT_FAILURE);
    }

    std::uint64_t seen = 0;
    std::vector<std::string> fields;
    while (std::getline(in, line)) {
        if (line.find_first_not_of(" \t\r\n") == std::string::npos) continue;
        if (seen == entries) {
            std::fprintf(stderr,
                         "error: %s declares %llu entries but has more data: '%s'\n",
                         path.c_str(), static_cast<unsigned long long>(entries), line.c_str());
            std::exit(EXIT_FAILURE);
        }
        ++seen;

        fields.clear();
        {
            std::istringstream record(line);
            std::string token;
            while (record >> token) fields.push_back(token);
        }
        if (fields.size() != expected_fields) {
            std::fprintf(stderr,
                         "error: entry %llu in %s has %zu fields, expected %zu ('%s')\n",
                         static_cast<unsigned long long>(seen), path.c_str(), fields.size(),
                         expected_fields, line.c_str());
            std::exit(EXIT_FAILURE);
        }

        std::uint32_t index[2] = {0, 0};
        for (int k = 0; k < 2; ++k) {
            const std::string& f = fields[static_cast<std::size_t>(k)];
            const auto [ptr, ec] = std::from_chars(f.data(), f.data() + f.size(), index[k]);
            if (ec != std::errc{} || ptr != f.data() + f.size()) {
                std::fprintf(stderr, "error: entry %llu in %s has a non-integer index '%s'\n",
                             static_cast<unsigned long long>(seen), path.c_str(), f.c_str());
                std::exit(EXIT_FAILURE);
            }
        }
        const std::uint32_t r = index[0];
        const std::uint32_t c = index[1];
        if (r < 1 || r > rows || c < 1 || c > rows) {
            std::fprintf(stderr,
                         "error: entry %llu in %s is out of range: (%u, %u) with n = %u\n",
                         static_cast<unsigned long long>(seen), path.c_str(), r, c, rows);
            std::exit(EXIT_FAILURE);
        }
        edges.emplace_back(r - 1, c - 1);
    }
    if (seen < entries) {
        std::fprintf(stderr, "error: %s declares %llu entries but ends after %llu\n",
                     path.c_str(), static_cast<unsigned long long>(entries),
                     static_cast<unsigned long long>(seen));
        std::exit(EXIT_FAILURE);
    }

    return build_graph(rows, std::move(edges));
}

