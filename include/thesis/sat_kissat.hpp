#pragma once

#include <vector>

namespace thesis {

struct SatResult {
  bool satisfiable = false;
  bool timed_out = false;
};

SatResult solve_cnf_kissat(std::vector<std::vector<int>> const& cnf, int timeout_ms = 0);

}  // namespace thesis
