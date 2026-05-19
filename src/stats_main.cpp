#include "thesis/bench_io.hpp"
#include "thesis/stats.hpp"

#include <exception>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
  if (argc != 2 && argc != 3) {
    std::cerr << "usage: thesis_stats <bench> [other.bench]\n";
    return 2;
  }

  try {
    auto first_file_stats = thesis::analyze_bench_file(argv[1]);
    auto first = thesis::read_bench(argv[1]);
    auto first_stats = thesis::compute_stats(first);
    thesis::print_bench_file_stats(std::cout, std::string(argv[1]) + " (file)", first_file_stats);
    thesis::print_stats(std::cout, std::string(argv[1]), first_stats);

    if (argc == 3) {
      auto second_file_stats = thesis::analyze_bench_file(argv[2]);
      auto second = thesis::read_bench(argv[2]);
      auto second_stats = thesis::compute_stats(second);
      thesis::print_bench_file_stats(std::cout, std::string(argv[2]) + " (file)", second_file_stats);
      thesis::print_stats(std::cout, std::string(argv[2]), second_stats);
      thesis::print_delta(std::cout, first_stats, second_stats);
    }
  } catch (std::exception const& ex) {
    std::cerr << "error: " << ex.what() << "\n";
    return 1;
  }

  return 0;
}
