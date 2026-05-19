#include "thesis/bench_io.hpp"
#include "thesis/grouped_synth.hpp"
#include "thesis/window_catalog.hpp"

#include <kitty/bit_operations.hpp>
#include <kitty/dynamic_truth_table.hpp>

#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct CliOptions {
  std::string in_path;
  std::optional<std::string> out_path;
  thesis::WindowCatalogOptions catalog;
  int grouped_cost = 0;
  int time_limit_ms = 3000;
};

std::string usage() {
  return "thesis_grouped_probe --in <input.bench> --only_inputs K --only_outputs M --grouped_cost S\n"
         "  [--out <output.bench>] [--time_limit_ms T]\n"
         "  [--cut_size N] [--cut_limit N] [--fanin_limit N] [--exact_cost N] [--max_cost N]\n";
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

bool parse_args(int argc, char** argv, CliOptions& opts, std::string& error) {
  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (is_flag(arg, "--help") || is_flag(arg, "-h")) {
      error = usage();
      return false;
    }
    if (is_flag(arg, "--in")) {
      if (i + 1 >= argc) {
        error = "Missing value for --in";
        return false;
      }
      opts.in_path = argv[++i];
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
    if (is_flag(arg, "--cut_size")) {
      if (!parse_int(argv, argc, i, "--cut_size", opts.catalog.cut_size, error)) return false;
      continue;
    }
    if (is_flag(arg, "--cut_limit")) {
      if (!parse_int(argv, argc, i, "--cut_limit", opts.catalog.cut_limit, error)) return false;
      continue;
    }
    if (is_flag(arg, "--fanin_limit")) {
      if (!parse_int(argv, argc, i, "--fanin_limit", opts.catalog.fanin_limit, error)) return false;
      continue;
    }
    if (is_flag(arg, "--only_inputs")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--only_inputs", value, error)) return false;
      opts.catalog.only_inputs = value;
      continue;
    }
    if (is_flag(arg, "--only_outputs")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--only_outputs", value, error)) return false;
      opts.catalog.only_outputs = value;
      continue;
    }
    if (is_flag(arg, "--exact_cost")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--exact_cost", value, error)) return false;
      opts.catalog.exact_cost = value;
      continue;
    }
    if (is_flag(arg, "--max_cost")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--max_cost", value, error)) return false;
      opts.catalog.max_cost = value;
      continue;
    }
    if (is_flag(arg, "--grouped_cost")) {
      if (!parse_int(argv, argc, i, "--grouped_cost", opts.grouped_cost, error)) return false;
      continue;
    }
    if (is_flag(arg, "--time_limit_ms")) {
      if (!parse_int(argv, argc, i, "--time_limit_ms", opts.time_limit_ms, error)) return false;
      continue;
    }

    error = "Unknown arg: " + std::string(arg) + "\n\n" + usage();
    return false;
  }

  if (opts.in_path.empty()) {
    error = "Flag --in is required.\n\n" + usage();
    return false;
  }
  if (!opts.catalog.only_inputs.has_value() || !opts.catalog.only_outputs.has_value()) {
    error = "Flags --only_inputs and --only_outputs are required.\n\n" + usage();
    return false;
  }
  if (opts.grouped_cost <= 0) {
    error = "Flag --grouped_cost must be positive.\n\n" + usage();
    return false;
  }
  return true;
}

thesis::TruthTableWithDontCare pattern_to_truth_table(std::string const& pattern) {
  int num_bits = static_cast<int>(pattern.size());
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

std::vector<std::vector<thesis::TruthTableWithDontCare>> to_truth_table_group(
    thesis::WindowGroup const& group) {
  std::vector<std::vector<thesis::TruthTableWithDontCare>> windows;
  windows.reserve(group.windows.size());
  for (auto const& window : group.windows) {
    std::vector<thesis::TruthTableWithDontCare> outputs;
    outputs.reserve(window.output_patterns.size());
    for (auto const& pattern : window.output_patterns) {
      outputs.push_back(pattern_to_truth_table(pattern));
    }
    windows.push_back(std::move(outputs));
  }
  return windows;
}

}  // namespace

int main(int argc, char** argv) {
  CliOptions opts;
  std::string error;
  if (!parse_args(argc, argv, opts, error)) {
    std::cerr << error << "\n";
    return 1;
  }

  auto ntk = thesis::read_bench(opts.in_path);
  auto groups = thesis::build_window_catalog(ntk, opts.catalog);
  if (groups.empty()) {
    std::cerr << "No window groups matched the requested parameters\n";
    return 1;
  }

  auto const& group = groups.front();
  auto windows = to_truth_table_group(group);
  auto result = thesis::grouped_small_synth_kissat_any(windows, opts.grouped_cost, opts.time_limit_ms);

  std::cout << "Grouped probe summary:\n";
  std::cout << "  inputs:        " << group.num_inputs << "\n";
  std::cout << "  outputs:       " << group.num_outputs << "\n";
  std::cout << "  windows:       " << group.windows.size() << "\n";
  std::cout << "  grouped_cost:  " << opts.grouped_cost << "\n";
  std::cout << "  time_limit_ms: " << opts.time_limit_ms << "\n";

  if (!result) {
    std::cout << "  result:        UNSAT/TIMEOUT\n";
    return 0;
  }

  std::cout << "  result:        SAT\n";
  std::cout << "  window_index:  " << result->window_index << "\n";
  std::cout << "  gate_count:    " << result->gate_count << "\n";

  if (opts.out_path.has_value()) {
    thesis::write_bench(result->synth.ntk, *opts.out_path);
    std::cout << "  wrote:         " << *opts.out_path << "\n";
  }

  return 0;
}
