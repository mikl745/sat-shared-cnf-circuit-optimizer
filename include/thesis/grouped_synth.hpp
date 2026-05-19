#pragma once

#include "thesis/smallsynth.hpp"

#include <optional>
#include <vector>

namespace thesis {

struct GroupedSynthResult {
  size_t window_index = 0;
  SmallSynthResult synth;
  int gate_count = 0;
  SatEncodingStats sat_stats;
};

class GroupedSynthTemplate {
 public:
  GroupedSynthTemplate(int num_inputs, int num_outputs, int num_gates);

  int num_inputs() const { return num_inputs_; }
  int num_outputs() const { return num_outputs_; }
  int num_gates() const { return num_gates_; }

  std::optional<GroupedSynthResult> solve_any(
      std::vector<std::vector<TruthTableWithDontCare>> const& windows,
      int time_limit_ms) const;

 private:
  int num_inputs_ = 0;
  int num_outputs_ = 0;
  int num_gates_ = 0;
};

std::optional<GroupedSynthResult> grouped_small_synth_kissat_any(
    std::vector<std::vector<TruthTableWithDontCare>> const& windows,
    int max_cost,
    int time_limit_ms);

}  // namespace thesis
