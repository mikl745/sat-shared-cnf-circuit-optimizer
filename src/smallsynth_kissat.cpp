#include "thesis/smallsynth.hpp"

#include <kitty/bit_operations.hpp>
#include <kitty/constructors.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <vector>

extern "C" {
#include "kissat.h"
}

namespace thesis {
namespace {

struct Gate2Lut {
  int in1;
  int in2;
  uint8_t tt4;
};

struct SynthCircuit {
  int nInputs = 0;
  int nOutputs = 0;
  std::vector<Gate2Lut> gates;
  std::vector<int> out_node;
  std::vector<bool> out_neg;
};

struct SynthAttemptResult {
  SynthCircuit circuit;
  SatEncodingStats stats;
};

struct VarPool {
  int next_var = 1;
  int new_var() { return next_var++; }
};

struct KissatTimeout {
  std::chrono::steady_clock::time_point start;
  int64_t limit_ms = 0;
};

int kissat_terminate_cb(void* data) {
  auto* timeout = static_cast<KissatTimeout*>(data);
  auto const now = std::chrono::steady_clock::now();
  auto const elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(now - timeout->start).count();
  return elapsed >= timeout->limit_ms;
}

struct KissatSolver {
  kissat* solver = nullptr;
  int clause_count = 0;

  KissatSolver() : solver(kissat_init()) { kissat_set_option(solver, "quiet", 1); }
  ~KissatSolver() { kissat_release(solver); }

  void add_clause(std::vector<int> const& clause) {
    for (int lit : clause) {
      kissat_add(solver, lit);
    }
    kissat_add(solver, 0);
    ++clause_count;
  }

  int value(int var) const { return kissat_value(solver, var); }
  int solve() { return kissat_solve(solver); }
};

int lit_for(int var, bool is_true) { return is_true ? var : -var; }

void add_exactly_one(KissatSolver& solver, std::vector<int> const& lits) {
  solver.add_clause(lits);
  for (size_t i = 0; i < lits.size(); ++i) {
    for (size_t j = i + 1; j < lits.size(); ++j) {
      solver.add_clause({-lits[i], -lits[j]});
    }
  }
}

std::string to_constraint_string(TruthTableWithDontCare const& tt) {
  int const num_vars = tt.value.num_vars();
  int const size = 1 << num_vars;
  std::string result(size, '?');

  for (int i = 0; i < size; ++i) {
    bool care = true;
    if (tt.care_mask.has_value()) {
      care = kitty::get_bit(*tt.care_mask, static_cast<uint32_t>(i));
    }
    if (!care) {
      result[i] = '?';
    } else {
      result[i] = kitty::get_bit(tt.value, static_cast<uint32_t>(i)) ? '1' : '0';
    }
  }

  return result;
}

std::optional<SynthAttemptResult> synthesize_fixed_gates_multiout(
    std::vector<std::string> const& outs, int nInputs, int nGates, int64_t per_attempt_ms,
    SmallSynthExactOptions const& opts) {
  if (nInputs <= 0 || nGates <= 0 || outs.empty()) {
    return std::nullopt;
  }

  int const nOutputs = static_cast<int>(outs.size());
  int const full_size = 1 << nInputs;
  for (auto const& out : outs) {
    if (static_cast<int>(out.size()) != full_size) {
      return std::nullopt;
    }
  }

  std::vector<int> relevant_assignments;
  relevant_assignments.reserve(full_size);
  for (int t = 0; t < full_size; ++t) {
    bool any_care = false;
    for (int output = 0; output < nOutputs; ++output) {
      if (outs[output][t] != '?') {
        any_care = true;
        break;
      }
    }
    if (any_care) {
      relevant_assignments.push_back(t);
    }
  }
  if (relevant_assignments.empty()) {
    return std::nullopt;
  }

  KissatSolver solver;
  VarPool pool;
  KissatTimeout timeout{std::chrono::steady_clock::now(), per_attempt_ms};
  kissat_set_terminate(solver.solver, &timeout, kissat_terminate_cb);
  auto const build_start = std::chrono::steady_clock::now();

  int const total_nodes = nInputs + nGates;
  std::vector<std::vector<int>> value_vars(total_nodes,
                                           std::vector<int>(relevant_assignments.size(), 0));

  auto get_value_var = [&](int node_id, size_t assignment_index) -> int {
    int& var = value_vars[node_id][assignment_index];
    if (var == 0) {
      var = pool.new_var();
    }
    return var;
  };

  for (int input = 0; input < nInputs; ++input) {
    for (size_t pos = 0; pos < relevant_assignments.size(); ++pos) {
      int t = relevant_assignments[pos];
      int bit_index = opts.reverse_input_bit_order ? (nInputs - 1 - input) : input;
      bool bit = ((t >> bit_index) & 1) != 0;
      solver.add_clause({lit_for(get_value_var(input, pos), bit)});
    }
  }

  std::vector<std::array<int, 4>> type_vars(nGates);
  for (int gate = 0; gate < nGates; ++gate) {
    for (int i = 0; i < 4; ++i) {
      type_vars[gate][i] = pool.new_var();
    }
  }

  std::vector<std::vector<std::tuple<int, int, int>>> predecessor_vars(nGates);
  for (int gate = 0; gate < nGates; ++gate) {
    int const max_pred_node = nInputs + gate;
    std::vector<int> onehot;
    for (int p = 0; p < max_pred_node; ++p) {
      for (int q = p + 1; q < max_pred_node; ++q) {
        int pred_var = pool.new_var();
        predecessor_vars[gate].push_back({p, q, pred_var});
        onehot.push_back(pred_var);
      }
    }
    add_exactly_one(solver, onehot);
  }

  std::vector<std::vector<std::array<int, 2>>> output_select(
      nOutputs, std::vector<std::array<int, 2>>(total_nodes, {0, 0}));
  for (int output = 0; output < nOutputs; ++output) {
    std::vector<int> onehot;
    for (int node = 0; node < total_nodes; ++node) {
      output_select[output][node][0] = pool.new_var();
      onehot.push_back(output_select[output][node][0]);
      if (opts.allow_output_negation) {
        output_select[output][node][1] = pool.new_var();
        onehot.push_back(output_select[output][node][1]);
      }
    }
    add_exactly_one(solver, onehot);
  }

  for (int gate = 0; gate < nGates; ++gate) {
    int const gate_node = nInputs + gate;
    for (auto const& [p, q, pred_var] : predecessor_vars[gate]) {
      for (size_t pos = 0; pos < relevant_assignments.size(); ++pos) {
        int gate_value = get_value_var(gate_node, pos);
        int p_value = get_value_var(p, pos);
        int q_value = get_value_var(q, pos);

        for (int b = 0; b <= 1; ++b) {
          for (int c = 0; c <= 1; ++c) {
            int idx = opts.legacy_tt4_order ? (2 * b + c) : (b + 2 * c);
            int type_var = type_vars[gate][idx];
            int p_lit = b ? p_value : -p_value;
            int q_lit = c ? q_value : -q_value;
            solver.add_clause({-pred_var, -p_lit, -q_lit, -type_var, gate_value});
            solver.add_clause({-pred_var, -p_lit, -q_lit, type_var, -gate_value});
          }
        }
      }
    }
  }

  for (size_t pos = 0; pos < relevant_assignments.size(); ++pos) {
    int t = relevant_assignments[pos];
    for (int output = 0; output < nOutputs; ++output) {
      char want = outs[output][t];
      if (want == '?') {
        continue;
      }
      bool out_bit = (want == '1');
      for (int node = 0; node < total_nodes; ++node) {
        solver.add_clause(
            {-output_select[output][node][0], lit_for(get_value_var(node, pos), out_bit)});
        if (opts.allow_output_negation) {
          solver.add_clause(
              {-output_select[output][node][1], lit_for(get_value_var(node, pos), !out_bit)});
        }
      }
    }
  }

  auto const build_end = std::chrono::steady_clock::now();
  int const res = solver.solve();
  auto const solve_end = std::chrono::steady_clock::now();
  if (res != 10) {
    return std::nullopt;
  }

  SynthAttemptResult result;
  auto& circuit = result.circuit;
  circuit.nInputs = nInputs;
  circuit.nOutputs = nOutputs;
  circuit.gates.resize(nGates);
  circuit.out_node.resize(nOutputs, -1);
  circuit.out_neg.resize(nOutputs, false);

  for (int gate = 0; gate < nGates; ++gate) {
    int chosen_p = -1;
    int chosen_q = -1;
    for (auto const& [p, q, pred_var] : predecessor_vars[gate]) {
      if (solver.value(pred_var) > 0) {
        chosen_p = p;
        chosen_q = q;
        break;
      }
    }
    if (chosen_p < 0) {
      return std::nullopt;
    }

    uint8_t tt4 = 0;
    for (int i = 0; i < 4; ++i) {
      if (solver.value(type_vars[gate][i]) > 0) {
        tt4 |= static_cast<uint8_t>(1u << i);
      }
    }
    circuit.gates[gate] = Gate2Lut{chosen_p, chosen_q, tt4};
  }

  for (int output = 0; output < nOutputs; ++output) {
    for (int node = 0; node < total_nodes; ++node) {
      if (solver.value(output_select[output][node][0]) > 0) {
        circuit.out_node[output] = node;
        circuit.out_neg[output] = false;
        break;
      }
      if (opts.allow_output_negation && solver.value(output_select[output][node][1]) > 0) {
        circuit.out_node[output] = node;
        circuit.out_neg[output] = true;
        break;
      }
    }
    if (circuit.out_node[output] < 0) {
      return std::nullopt;
    }
  }

  result.stats.variables = pool.next_var - 1;
  result.stats.clauses = solver.clause_count;
  result.stats.relevant_assignments = static_cast<int>(relevant_assignments.size());
  result.stats.cnf_build_ms = static_cast<int>(
      std::chrono::duration_cast<std::chrono::milliseconds>(build_end - build_start).count());
  result.stats.sat_solve_ms = static_cast<int>(
      std::chrono::duration_cast<std::chrono::milliseconds>(solve_end - build_end).count());
  return result;
}

kitty::dynamic_truth_table tt2_from_tt4(uint8_t tt4, bool legacy_tt4_order) {
  kitty::dynamic_truth_table tt(2);
  for (int idx = 0; idx < 4; ++idx) {
    int source_idx = legacy_tt4_order ? ((idx == 1) ? 2 : (idx == 2) ? 1 : idx) : idx;
    if ((tt4 >> source_idx) & 1u) {
      kitty::set_bit(tt, static_cast<uint32_t>(idx));
    } else {
      kitty::clear_bit(tt, static_cast<uint32_t>(idx));
    }
  }
  return tt;
}

mockturtle::klut_network::signal create_explicit_not(mockturtle::klut_network& ntk,
                                                     mockturtle::klut_network::signal input) {
  kitty::dynamic_truth_table tt(1);
  kitty::create_nth_var(tt, 0);
  tt = ~tt;
  return ntk.create_node({input}, tt);
}

SmallSynthResult build_klut_from_synth(SynthCircuit const& circuit, SatEncodingStats const& stats,
                                       bool legacy_tt4_order) {
  mockturtle::klut_network ntk;
  std::vector<mockturtle::klut_network::signal> node_signals;
  node_signals.reserve(circuit.nInputs + circuit.gates.size());

  for (int i = 0; i < circuit.nInputs; ++i) {
    node_signals.push_back(ntk.create_pi());
  }

  for (auto const& gate : circuit.gates) {
    auto signal = ntk.create_node({node_signals.at(gate.in1), node_signals.at(gate.in2)},
                                  tt2_from_tt4(gate.tt4, legacy_tt4_order));
    node_signals.push_back(signal);
  }

  SmallSynthResult result;
  result.cost = static_cast<int>(circuit.gates.size());
  result.sat_stats = stats;
  result.outputs.reserve(circuit.nOutputs);
  for (int output = 0; output < circuit.nOutputs; ++output) {
    auto signal = node_signals.at(circuit.out_node[output]);
    if (circuit.out_neg[output]) {
      signal = create_explicit_not(ntk, signal);
    }
    ntk.create_po(signal);
    result.outputs.push_back(signal);
  }
  result.ntk = std::move(ntk);
  return result;
}

}  // namespace

std::optional<SmallSynthResult> small_synth_kissat(
    std::vector<TruthTableWithDontCare> const& outs, int max_cost, int time_limit_ms) {
  if (outs.empty()) {
    return std::nullopt;
  }

  int const nInputs = outs.front().value.num_vars();
  if (nInputs <= 0) {
    return std::nullopt;
  }
  for (auto const& output : outs) {
    if (output.value.num_vars() != nInputs) {
      return std::nullopt;
    }
  }

  std::vector<std::string> constraints;
  constraints.reserve(outs.size());
  for (auto const& output : outs) {
    constraints.push_back(to_constraint_string(output));
  }

  auto const global_start = std::chrono::steady_clock::now();
  for (int gates = 1; gates <= max_cost; ++gates) {
    auto const now = std::chrono::steady_clock::now();
    auto const elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - global_start).count();
    int64_t const remaining = static_cast<int64_t>(time_limit_ms) - elapsed;
    if (remaining <= 0) {
      return std::nullopt;
    }

    auto synthesized =
        synthesize_fixed_gates_multiout(constraints, nInputs, gates, remaining, {});
    if (synthesized) {
      return build_klut_from_synth(synthesized->circuit, synthesized->stats, false);
    }
  }

  return std::nullopt;
}

std::optional<SmallSynthResult> small_synth_kissat_exact(
    std::vector<TruthTableWithDontCare> const& outs, int exact_cost, int time_limit_ms,
    SmallSynthExactOptions const& opts) {
  if (outs.empty() || exact_cost <= 0 || time_limit_ms <= 0) {
    return std::nullopt;
  }

  int const nInputs = outs.front().value.num_vars();
  if (nInputs <= 0) {
    return std::nullopt;
  }
  for (auto const& output : outs) {
    if (output.value.num_vars() != nInputs) {
      return std::nullopt;
    }
  }

  std::vector<std::string> constraints;
  constraints.reserve(outs.size());
  for (auto const& output : outs) {
    constraints.push_back(to_constraint_string(output));
  }

  auto synthesized = synthesize_fixed_gates_multiout(constraints, nInputs, exact_cost, time_limit_ms,
                                                     opts);
  if (!synthesized) {
    return std::nullopt;
  }
  return build_klut_from_synth(synthesized->circuit, synthesized->stats, opts.legacy_tt4_order);
}

}  // namespace thesis
