#include "thesis/bench_io.hpp"

#include "thesis/bench_reader_ext.hpp"
#include <lorina/bench.hpp>
#include <mockturtle/io/write_bench.hpp>

#include <fstream>
#include <stdexcept>

namespace thesis {

mockturtle::klut_network read_bench(std::string const& path) {
  mockturtle::klut_network ntk;
  auto const result = lorina::read_bench(path, thesis::bench_reader_ext(ntk));
  if (result != lorina::return_code::success) {
    throw std::runtime_error("Failed to parse BENCH: " + path);
  }
  return ntk;
}

void write_bench(mockturtle::klut_network const& ntk, std::string const& path) {
  std::ofstream os(path);
  if (!os) {
    throw std::runtime_error("Failed to open output BENCH: " + path);
  }
  mockturtle::write_bench(ntk, os);
}

}  // namespace thesis
