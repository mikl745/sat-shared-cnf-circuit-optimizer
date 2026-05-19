#include "thesis/bench_io.hpp"
#include "thesis/equiv.hpp"
#include "thesis/grouped_synth.hpp"
#include "thesis/normalize.hpp"
#include "thesis/window_catalog.hpp"
#include "thesis/window_replace.hpp"

#include <kitty/bit_operations.hpp>
#include <kitty/dynamic_truth_table.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <mockturtle/algorithms/cleanup.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

struct CliOptions {
  std::string in_path;
  std::optional<std::string> out_path;
  std::optional<std::string> out_dir;
  thesis::WindowCatalogOptions catalog;
  int per_group_time_limit_ms = 3000;
  int total_time_limit_ms = 30000;
  int per_window_budget_ms = 0;
  double grouped_budget_factor = 1.0;
  int max_windows_per_chunk = 0;
  bool stop_on_first_sat = true;
  bool validate = true;
};

struct BlockKey {
  int num_inputs = 0;
  int num_outputs = 0;
  int cost = 0;

  bool operator==(BlockKey const& other) const {
    return num_inputs == other.num_inputs && num_outputs == other.num_outputs && cost == other.cost;
  }
};

struct BlockKeyHash {
  std::size_t operator()(BlockKey const& key) const {
    std::size_t seed = static_cast<std::size_t>(key.num_inputs);
    seed ^= static_cast<std::size_t>(key.num_outputs) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
    seed ^= static_cast<std::size_t>(key.cost) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
    return seed;
  }
};

struct BlockWindowRef {
  std::size_t group_index = 0;
  std::size_t window_index = 0;
};

struct WindowBlock {
  BlockKey key;
  std::vector<BlockWindowRef> refs;
  std::vector<std::vector<thesis::TruthTableWithDontCare>> windows;
  std::size_t total_windows = 0;
  std::size_t chunk_index = 0;
  std::size_t chunk_count = 1;
};

std::string usage() {
  return "thesis_grouped_scan --in <input.bench>\n"
         "  [--out <output.bench>] [--out_dir <dir>]\n"
         "  [--per_group_time_limit_ms T] [--total_time_limit_ms T]\n"
         "  [--per_window_budget_ms T] [--grouped_budget_factor F]\n"
         "  [--max_windows_per_chunk N]\n"
         "  [--stop_on_first_sat 0|1] [--validate 0|1]\n"
         "  [--cut_size N] [--cut_limit N] [--fanin_limit N]\n"
         "  [--only_inputs N] [--only_outputs N] [--exact_cost N] [--max_cost N]\n";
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

bool parse_double(char** argv, int argc, int& i, std::string_view flag, double& dst, std::string& error) {
  if (i + 1 >= argc) {
    error = "Missing value for " + std::string(flag);
    return false;
  }
  try {
    dst = std::stod(argv[++i]);
  } catch (...) {
    error = "Invalid floating point value for " + std::string(flag);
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
    if (is_flag(arg, "--out_dir")) {
      if (i + 1 >= argc) {
        error = "Missing value for --out_dir";
        return false;
      }
      opts.out_dir = std::string(argv[++i]);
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
    if (is_flag(arg, "--per_group_time_limit_ms")) {
      if (!parse_int(argv, argc, i, "--per_group_time_limit_ms", opts.per_group_time_limit_ms, error)) {
        return false;
      }
      continue;
    }
    if (is_flag(arg, "--total_time_limit_ms")) {
      if (!parse_int(argv, argc, i, "--total_time_limit_ms", opts.total_time_limit_ms, error)) {
        return false;
      }
      continue;
    }
    if (is_flag(arg, "--per_window_budget_ms")) {
      if (!parse_int(argv, argc, i, "--per_window_budget_ms", opts.per_window_budget_ms, error)) {
        return false;
      }
      continue;
    }
    if (is_flag(arg, "--grouped_budget_factor")) {
      if (!parse_double(argv, argc, i, "--grouped_budget_factor", opts.grouped_budget_factor, error)) {
        return false;
      }
      continue;
    }
    if (is_flag(arg, "--max_windows_per_chunk")) {
      if (!parse_int(argv, argc, i, "--max_windows_per_chunk", opts.max_windows_per_chunk, error)) {
        return false;
      }
      continue;
    }
    if (is_flag(arg, "--stop_on_first_sat")) {
      int value = 1;
      if (!parse_int(argv, argc, i, "--stop_on_first_sat", value, error)) return false;
      opts.stop_on_first_sat = (value != 0);
      continue;
    }
    if (is_flag(arg, "--validate")) {
      int value = 1;
      if (!parse_int(argv, argc, i, "--validate", value, error)) return false;
      opts.validate = (value != 0);
      continue;
    }

    error = "Unknown arg: " + std::string(arg) + "\n\n" + usage();
    return false;
  }

  if (opts.in_path.empty()) {
    error = "Flag --in is required.\n\n" + usage();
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

std::vector<WindowBlock> build_blocks(std::vector<thesis::WindowGroup> const& groups,
                                     int max_windows_per_chunk) {
  std::unordered_map<BlockKey, std::size_t, BlockKeyHash> index_by_key;
  std::vector<WindowBlock> merged_blocks;

  for (std::size_t group_index = 0; group_index < groups.size(); ++group_index) {
    auto const& group = groups[group_index];
    for (std::size_t window_index = 0; window_index < group.windows.size(); ++window_index) {
      auto const& window = group.windows[window_index];
      BlockKey key{group.num_inputs, group.num_outputs, window.cost};

      auto it = index_by_key.find(key);
      if (it == index_by_key.end()) {
        it = index_by_key.emplace(key, merged_blocks.size()).first;
        merged_blocks.push_back(WindowBlock{key, {}, {}});
      }

      auto& block = merged_blocks[it->second];
      block.refs.push_back(BlockWindowRef{group_index, window_index});

      std::vector<thesis::TruthTableWithDontCare> outputs;
      outputs.reserve(window.output_patterns.size());
      for (auto const& pattern : window.output_patterns) {
        outputs.push_back(pattern_to_truth_table(pattern));
      }
      block.windows.push_back(std::move(outputs));
    }
  }

  std::vector<WindowBlock> blocks;
  for (auto& block : merged_blocks) {
    block.total_windows = block.refs.size();
    if (max_windows_per_chunk <= 0 ||
        block.refs.size() <= static_cast<std::size_t>(max_windows_per_chunk)) {
      block.chunk_index = 0;
      block.chunk_count = 1;
      blocks.push_back(std::move(block));
      continue;
    }

    std::size_t const chunk_size = static_cast<std::size_t>(max_windows_per_chunk);
    std::size_t const chunk_count = (block.refs.size() + chunk_size - 1) / chunk_size;
    for (std::size_t chunk_index = 0; chunk_index < chunk_count; ++chunk_index) {
      std::size_t const begin = chunk_index * chunk_size;
      std::size_t const end = std::min(begin + chunk_size, block.refs.size());

      WindowBlock chunk;
      chunk.key = block.key;
      chunk.total_windows = block.refs.size();
      chunk.chunk_index = chunk_index;
      chunk.chunk_count = chunk_count;
      chunk.refs.insert(chunk.refs.end(),
                        block.refs.begin() + static_cast<std::ptrdiff_t>(begin),
                        block.refs.begin() + static_cast<std::ptrdiff_t>(end));
      chunk.windows.insert(chunk.windows.end(),
                           block.windows.begin() + static_cast<std::ptrdiff_t>(begin),
                           block.windows.begin() + static_cast<std::ptrdiff_t>(end));
      blocks.push_back(std::move(chunk));
    }
  }

  std::sort(blocks.begin(), blocks.end(), [](WindowBlock const& lhs, WindowBlock const& rhs) {
    return std::make_tuple(lhs.key.num_inputs, lhs.key.num_outputs, lhs.key.cost,
                           lhs.total_windows, lhs.chunk_index, lhs.refs.size()) <
           std::make_tuple(rhs.key.num_inputs, rhs.key.num_outputs, rhs.key.cost,
                           rhs.total_windows, rhs.chunk_index, rhs.refs.size());
  });

  return blocks;
}

std::string block_output_path(std::string const& out_dir, BlockKey const& key, std::size_t block_index,
                              std::size_t local_window_index) {
  return out_dir + "/block_" + std::to_string(block_index) + "."
         + std::to_string(key.num_inputs) + "x" + std::to_string(key.num_outputs)
         + ".cost" + std::to_string(key.cost) + ".win" + std::to_string(local_window_index)
         + ".bench";
}

int compute_block_budget_ms(CliOptions const& opts, WindowBlock const& block, int remaining_ms) {
  int requested_budget = opts.per_group_time_limit_ms;
  if (opts.per_window_budget_ms > 0) {
    double const scaled =
        static_cast<double>(opts.per_window_budget_ms) *
        static_cast<double>(block.windows.size()) *
        opts.grouped_budget_factor;
    requested_budget = static_cast<int>(std::ceil(scaled));
  }
  requested_budget = std::max(1, requested_budget);
  requested_budget = std::min(requested_budget, opts.per_group_time_limit_ms);
  return std::min(requested_budget, remaining_ms);
}

}  // namespace

int main(int argc, char** argv) {
  CliOptions opts;
  std::string error;
  if (!parse_args(argc, argv, opts, error)) {
    std::cerr << error << "\n";
    return 1;
  }

  auto input_ntk = thesis::read_bench(opts.in_path);
  auto working_ntk = thesis::prepare_window_catalog_network(input_ntk);
  auto groups = thesis::build_window_catalog_prepared(working_ntk, opts.catalog);
  auto blocks = build_blocks(groups, opts.max_windows_per_chunk);

  if (opts.out_dir.has_value()) {
    std::filesystem::create_directories(*opts.out_dir);
  }

  std::cout << "Grouped scan summary:\n";
  std::cout << "  groups: " << groups.size() << "\n";
  std::cout << "  blocks: " << blocks.size() << "\n";

  auto const start = std::chrono::steady_clock::now();
  int sat_blocks = 0;
  bool applied_replacement = false;
  mockturtle::klut_network best_ntk = working_ntk;
  thesis::SatEncodingStats winning_sat_stats;
  BlockKey winning_block_key{};

  for (std::size_t i = 0; i < blocks.size(); ++i) {
    auto const now = std::chrono::steady_clock::now();
    auto const elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count();
    int remaining = opts.total_time_limit_ms - static_cast<int>(elapsed);
    if (remaining <= 0) {
      std::cout << "  stopped_by_total_time_limit: yes\n";
      break;
    }

    auto const& block = blocks[i];
    if (block.key.cost <= 1) {
      continue;
    }

    int max_cost = block.key.cost - 1;
    int block_budget = compute_block_budget_ms(opts, block, remaining);
    auto result = thesis::grouped_small_synth_kissat_any(block.windows, max_cost, block_budget);

    std::cout << "  block[" << i << "]: "
              << block.key.num_inputs << "x" << block.key.num_outputs
              << " cost=" << block.key.cost
              << " windows=" << block.windows.size();
    if (block.chunk_count > 1) {
      std::cout << "/" << block.total_windows
                << " chunk=" << (block.chunk_index + 1) << "/" << block.chunk_count;
    }
    std::cout << " budget_ms=" << block_budget;

    if (!result) {
      std::cout << " -> UNSAT/TIMEOUT\n";
      continue;
    }

    ++sat_blocks;
    auto const& ref = block.refs[result->window_index];
    std::cout << " -> SAT"
              << " selected_local_window=" << result->window_index
              << " original_group=" << ref.group_index
              << " original_window=" << ref.window_index
              << " synth_cost=" << result->gate_count << "\n";

    auto const& selected_window = groups.at(ref.group_index).windows.at(ref.window_index);
    auto candidate = thesis::apply_window_replacement(working_ntk, selected_window, result->synth);
    if (!candidate.has_value()) {
      std::cout << "    apply: failed\n";
      continue;
    }

    auto normalized_candidate = thesis::remove_not_gates(mockturtle::cleanup_dangling(*candidate));
    if (opts.validate && !thesis::equivalent_sat(working_ntk, normalized_candidate)) {
      std::cout << "    validate: failed\n";
      continue;
    }

    applied_replacement = true;
    best_ntk = std::move(normalized_candidate);
    winning_sat_stats = result->sat_stats;
    winning_block_key = block.key;
    std::cout << "    apply: ok\n";

    if (opts.out_dir.has_value()) {
      auto path = block_output_path(*opts.out_dir, block.key, i, result->window_index);
      thesis::write_bench(result->synth.ntk, path);
      std::cout << "    wrote: " << path << "\n";
    }

    if (opts.out_path.has_value()) {
      thesis::write_bench(best_ntk, *opts.out_path);
      std::cout << "    wrote_optimized_network: " << *opts.out_path << "\n";
    }

    if (opts.stop_on_first_sat) {
      break;
    }
  }

  std::cout << "  sat_blocks: " << sat_blocks << "\n";
  std::cout << "  applied_replacement: " << (applied_replacement ? "yes" : "no") << "\n";
  if (applied_replacement) {
    std::cout << "  Winning SAT vars: " << winning_sat_stats.variables << "\n";
    std::cout << "  Winning SAT clauses: " << winning_sat_stats.clauses << "\n";
    std::cout << "  Winning SAT care rows: " << winning_sat_stats.relevant_assignments << "\n";
    std::cout << "  Winning SAT windows: " << winning_sat_stats.group_windows << "\n";
    std::cout << "  Winning block: " << winning_block_key.num_inputs << "x"
              << winning_block_key.num_outputs << " cost=" << winning_block_key.cost << "\n";
  }
  return 0;
}
