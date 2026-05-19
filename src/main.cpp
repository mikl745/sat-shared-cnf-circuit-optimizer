#include "thesis/bench_io.hpp"
#include "thesis/cli_args.hpp"
#include "thesis/equiv.hpp"
#include "thesis/optimizer.hpp"
#include "thesis/stats.hpp"

#include <mockturtle/algorithms/cleanup.hpp>

#include <exception>
#include <iostream>

int main(int argc, char** argv) {
  auto parsed = thesis::parse_args(argc, argv);
  if (!parsed.ok) {
    std::cerr << parsed.error << "\n";
    return 2;
  }

  try {
    auto input_file_stats = thesis::analyze_bench_file(parsed.opts.in_bench_path);
    auto input = thesis::read_bench(parsed.opts.in_bench_path);
    auto before_stats = thesis::compute_stats(input);
    auto output = thesis::optimize(input, parsed.opts);
    auto after_stats = thesis::compute_stats(output);

    if (parsed.opts.validate) {
      if (!thesis::equivalent_sat(input, output)) {
        std::cerr << "error: validation failed, optimized circuit is not equivalent\n";
        return 1;
      }
    }

    thesis::write_bench(output, parsed.opts.out_bench_path);
    thesis::print_bench_file_stats(std::cout, "Input file", input_file_stats);
    if (input_file_stats.dangling_cost > 0) {
      std::cout << "Preprocess: removed " << input_file_stats.dangling_cost
                << " dangling cost-gates before optimization\n";
    }
    thesis::print_stats(std::cout, "Input", before_stats);
    thesis::print_stats(std::cout, "Output", after_stats);
    thesis::print_delta(std::cout, before_stats, after_stats);
    std::cout << "Result: "
              << (after_stats.cost < before_stats.cost ? "improved"
                  : after_stats.cost == before_stats.cost ? "no cost improvement"
                                                          : "worse by cost")
              << "\n";
    std::cout << "Wrote optimized BENCH to: " << parsed.opts.out_bench_path << "\n";
  } catch (std::exception const& ex) {
    std::cerr << "error: " << ex.what() << "\n";
    return 1;
  }

  return 0;
}
