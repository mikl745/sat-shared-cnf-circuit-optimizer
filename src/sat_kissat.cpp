#include "thesis/sat_kissat.hpp"

#include <chrono>

extern "C" {
#include "kissat.h"
}

namespace thesis {

struct KissatTimeout {
  std::chrono::steady_clock::time_point start;
  int limit_ms = 0;
};

static int kissat_terminate_cb(void* ptr) {
  auto* timeout = static_cast<KissatTimeout*>(ptr);
  if (timeout == nullptr || timeout->limit_ms <= 0) {
    return 0;
  }
  auto const elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - timeout->start)
                              .count();
  return elapsed_ms >= timeout->limit_ms;
}

SatResult solve_cnf_kissat(std::vector<std::vector<int>> const& cnf, int timeout_ms) {
  kissat* solver = kissat_init();
  kissat_set_option(solver, "quiet", 1);

  KissatTimeout timeout;
  if (timeout_ms > 0) {
    timeout.start = std::chrono::steady_clock::now();
    timeout.limit_ms = timeout_ms;
    kissat_set_terminate(solver, &timeout, kissat_terminate_cb);
  }

  for (auto const& clause : cnf) {
    for (int lit : clause) {
      kissat_add(solver, lit);
    }
    kissat_add(solver, 0);
  }

  int const res = kissat_solve(solver);
  kissat_release(solver);
  return SatResult{res == 10, res == 0};
}

}  // namespace thesis
