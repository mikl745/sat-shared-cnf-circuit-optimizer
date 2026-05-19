#pragma once

#include <kitty/dynamic_truth_table.hpp>
#include <mockturtle/networks/klut.hpp>

#include <optional>
#include <vector>

namespace thesis {

struct SatEncodingStats {
  int variables = 0;
  int clauses = 0;
  int relevant_assignments = 0;
  int group_windows = 0;
  int cnf_build_ms = 0;
  int sat_solve_ms = 0;
};

struct TruthTableWithDontCare {
  kitty::dynamic_truth_table value;
  std::optional<kitty::dynamic_truth_table> care_mask;
};

struct SmallSynthResult {
  mockturtle::klut_network ntk;
  std::vector<mockturtle::klut_network::signal> outputs;
  int cost = 0;
  SatEncodingStats sat_stats;
};

struct SmallSynthExactOptions {
  bool allow_output_negation = true;
  bool legacy_tt4_order = false;
  bool reverse_input_bit_order = false;
};

std::optional<SmallSynthResult> small_synth_kissat(
    std::vector<TruthTableWithDontCare> const& outs, int max_cost, int time_limit_ms);

std::optional<SmallSynthResult> small_synth_kissat_exact(
    std::vector<TruthTableWithDontCare> const& outs, int exact_cost, int time_limit_ms,
    SmallSynthExactOptions const& opts = {});

}  // namespace thesis
