#include "thesis/bench_io.hpp"
#include "thesis/equiv.hpp"
#include "thesis/smallsynth.hpp"

#include <kitty/bit_operations.hpp>
#include <kitty/dynamic_truth_table.hpp>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct CliOptions {
  std::vector<std::string> patterns;
  int exact_cost = 0;
  int time_limit_sec = 60;
  bool allow_output_negation = false;
  bool legacy_tt4_order = true;
  bool reverse_input_bit_order = true;
  std::optional<std::string> out_path;
};

std::string usage() {
  return "thesis_tt_synth --tt <pattern> [--tt <pattern> ...] --exact_cost N "
         "[--time_limit_sec T] [--allow_output_negation 0|1] "
         "[--legacy_tt4_order 0|1] [--reverse_input_bit_order 0|1] "
         "[--out output.bench]";
}

bool is_flag(std::string_view arg, std::string_view flag) { return arg == flag; }

bool parse_int(char** argv, int argc, int& i, std::string_view flag, int& dst, std::string& error) {
  if (i + 1 >= argc) {
    error = "Missing value for " + std::string(flag);
    return false;
  }
  try {
    dst = std::stoi(argv[++i]);
  } catch (...) {
    error = "Invalid integer for " + std::string(flag);
    return false;
  }
  return true;
}

bool is_power_of_two(size_t n) { return n > 0 && (n & (n - 1)) == 0; }

bool parse_args(int argc, char** argv, CliOptions& opts, std::string& error) {
  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (is_flag(arg, "--help") || is_flag(arg, "-h")) {
      error = usage();
      return false;
    }
    if (is_flag(arg, "--tt")) {
      if (i + 1 >= argc) {
        error = "Missing value for --tt";
        return false;
      }
      opts.patterns.emplace_back(argv[++i]);
      continue;
    }
    if (is_flag(arg, "--exact_cost")) {
      if (!parse_int(argv, argc, i, "--exact_cost", opts.exact_cost, error)) return false;
      continue;
    }
    if (is_flag(arg, "--time_limit_sec")) {
      if (!parse_int(argv, argc, i, "--time_limit_sec", opts.time_limit_sec, error)) return false;
      continue;
    }
    if (is_flag(arg, "--out")) {
      if (i + 1 >= argc) {
        error = "Missing value for --out";
        return false;
      }
      opts.out_path = std::string(argv[++i]);
      continue;
    }
    if (is_flag(arg, "--allow_output_negation")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--allow_output_negation", value, error)) return false;
      opts.allow_output_negation = value != 0;
      continue;
    }
    if (is_flag(arg, "--legacy_tt4_order")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--legacy_tt4_order", value, error)) return false;
      opts.legacy_tt4_order = value != 0;
      continue;
    }
    if (is_flag(arg, "--reverse_input_bit_order")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--reverse_input_bit_order", value, error)) return false;
      opts.reverse_input_bit_order = value != 0;
      continue;
    }
    error = "Unknown arg: " + std::string(arg) + "\n\n" + usage();
    return false;
  }

  if (opts.patterns.empty()) {
    error = "At least one --tt is required.\n\n" + usage();
    return false;
  }
  if (opts.exact_cost <= 0) {
    error = "--exact_cost must be positive.\n\n" + usage();
    return false;
  }
  if (opts.time_limit_sec <= 0) {
    error = "--time_limit_sec must be positive.\n\n" + usage();
    return false;
  }

  size_t const pattern_size = opts.patterns.front().size();
  if (!is_power_of_two(pattern_size)) {
    error = "Truth-table length must be a power of two.";
    return false;
  }
  for (auto const& pattern : opts.patterns) {
    if (pattern.size() != pattern_size) {
      error = "All truth tables must have the same length.";
      return false;
    }
    for (char ch : pattern) {
      if (ch != '0' && ch != '1' && ch != '?') {
        error = "Truth tables may only contain 0, 1, or ?.";
        return false;
      }
    }
  }

  return true;
}

thesis::TruthTableWithDontCare pattern_to_truth_table(std::string const& pattern) {
  int const num_bits = static_cast<int>(pattern.size());
  int num_vars = 0;
  while ((1 << num_vars) < num_bits) {
    ++num_vars;
  }

  kitty::dynamic_truth_table value(num_vars);
  kitty::dynamic_truth_table care(num_vars);
  for (int i = 0; i < num_bits; ++i) {
    if (pattern[i] == '1') {
      kitty::set_bit(value, static_cast<uint32_t>(i));
      kitty::set_bit(care, static_cast<uint32_t>(i));
    } else if (pattern[i] == '0') {
      kitty::clear_bit(value, static_cast<uint32_t>(i));
      kitty::set_bit(care, static_cast<uint32_t>(i));
    } else {
      kitty::clear_bit(value, static_cast<uint32_t>(i));
      kitty::clear_bit(care, static_cast<uint32_t>(i));
    }
  }
  return thesis::TruthTableWithDontCare{std::move(value), std::move(care)};
}

bool matches_pattern(kitty::dynamic_truth_table const& tt, std::string const& pattern) {
  for (int i = 0; i < static_cast<int>(pattern.size()); ++i) {
    if (pattern[i] == '?') {
      continue;
    }
    bool const bit = kitty::get_bit(tt, static_cast<uint32_t>(i));
    if ((pattern[i] == '1') != bit) {
      return false;
    }
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  CliOptions opts;
  std::string error;
  if (!parse_args(argc, argv, opts, error)) {
    std::cerr << error << "\n";
    return 1;
  }

  std::vector<thesis::TruthTableWithDontCare> outputs;
  outputs.reserve(opts.patterns.size());
  for (auto const& pattern : opts.patterns) {
    outputs.push_back(pattern_to_truth_table(pattern));
  }

  auto const start = std::chrono::steady_clock::now();
  thesis::SmallSynthExactOptions synth_opts;
  synth_opts.allow_output_negation = opts.allow_output_negation;
  synth_opts.legacy_tt4_order = opts.legacy_tt4_order;
  synth_opts.reverse_input_bit_order = opts.reverse_input_bit_order;
  auto result = thesis::small_synth_kissat_exact(outputs, opts.exact_cost,
                                                 opts.time_limit_sec * 1000, synth_opts);
  auto const elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
          .count();

  std::cout << "result=" << (result ? "SAT" : "UNSAT_OR_TIMEOUT") << "\n";
  std::cout << "elapsed_ms=" << elapsed_ms << "\n";
  std::cout << "exact_cost=" << opts.exact_cost << "\n";
  std::cout << "outputs=" << opts.patterns.size() << "\n";
  std::cout << "allow_output_negation=" << (opts.allow_output_negation ? 1 : 0) << "\n";
  std::cout << "legacy_tt4_order=" << (opts.legacy_tt4_order ? 1 : 0) << "\n";
  std::cout << "reverse_input_bit_order=" << (opts.reverse_input_bit_order ? 1 : 0) << "\n";

  if (!result) {
    return 0;
  }

  bool verified = true;
  auto synthesized_tts = thesis::compute_output_truth_tables(result->ntk);
  if (synthesized_tts.size() != opts.patterns.size()) {
    verified = false;
  } else {
    for (size_t i = 0; i < synthesized_tts.size(); ++i) {
      if (!matches_pattern(synthesized_tts[i], opts.patterns[i])) {
        verified = false;
        break;
      }
    }
  }

  std::cout << "verified=" << (verified ? 1 : 0) << "\n";
  std::cout << "cost=" << result->cost << "\n";
  std::cout << "sat_vars=" << result->sat_stats.variables << "\n";
  std::cout << "sat_clauses=" << result->sat_stats.clauses << "\n";
  std::cout << "relevant_assignments=" << result->sat_stats.relevant_assignments << "\n";
  std::cout << "cnf_build_ms=" << result->sat_stats.cnf_build_ms << "\n";
  std::cout << "sat_solve_ms=" << result->sat_stats.sat_solve_ms << "\n";

  if (opts.out_path.has_value()) {
    thesis::write_bench(result->ntk, *opts.out_path);
    std::cout << "out=" << *opts.out_path << "\n";
  }

  return verified ? 0 : 2;
}
