#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "board.h"
#include "search.h"
#include "tt.h"

constexpr int EXPLAIN_DEFAULT_DEPTH = 5;
constexpr int EXPLAIN_MAX_DEPTH = 10;

std::vector<std::string> explain_search(const Board& root, const std::vector<std::uint64_t>& history,
                                        const SearchResult& result, const TranspositionTable* tt,
                                        int depth_cap = EXPLAIN_DEFAULT_DEPTH);
