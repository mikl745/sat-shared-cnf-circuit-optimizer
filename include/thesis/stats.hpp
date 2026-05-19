#pragma once

#include <mockturtle/networks/klut.hpp>

#include <iosfwd>
#include <string>

namespace thesis {

struct BenchFileStats {
  uint32_t raw_cost = 0;
  uint32_t live_cost = 0;
  uint32_t dangling_cost = 0;
};

struct CircuitStats {
  uint32_t pis = 0;
  uint32_t pos = 0;
  uint32_t cost = 0;
  uint32_t size = 0;
  uint32_t depth = 0;
  uint32_t max_fanin = 0;
};

BenchFileStats analyze_bench_file(std::string const& path);
CircuitStats compute_stats(mockturtle::klut_network const& ntk);
void print_bench_file_stats(std::ostream& os, std::string const& label, BenchFileStats const& stats);
void print_stats(std::ostream& os, std::string const& label, CircuitStats const& stats);
void print_delta(std::ostream& os, CircuitStats const& before, CircuitStats const& after);

}  // namespace thesis
