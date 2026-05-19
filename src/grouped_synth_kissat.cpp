#include "thesis/grouped_synth.hpp"

#include <kitty/bit_operations.hpp>
#include <kitty/constructors.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <tuple>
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

struct GroupedAttemptResult {
  size_t selected_window = 0;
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
    if (care) {
      result[i] = kitty::get_bit(tt.value, static_cast<uint32_t>(i)) ? '1' : '0';
    }
  }

  return result;
}

struct TemplateEncoding {
  int num_inputs = 0;
  int num_outputs = 0;
  int num_gates = 0;
  int total_nodes = 0;
  std::vector<std::vector<int>> base_clauses;
  std::vector<std::vector<int>> value_vars;
  std::vector<std::array<int, 4>> type_vars;
  std::vector<std::vector<std::tuple<int, int, int>>> predecessor_vars;
  std::vector<std::vector<std::array<int, 2>>> output_select;
  int next_var = 1;
};

TemplateEncoding build_template_encoding(int num_inputs, int num_outputs, int num_gates) {
  TemplateEncoding encoding;
  encoding.num_inputs = num_inputs;
  encoding.num_outputs = num_outputs;
  encoding.num_gates = num_gates;
  encoding.total_nodes = num_inputs + num_gates;

  VarPool pool;
  encoding.value_vars.assign(
      encoding.total_nodes, std::vector<int>(static_cast<size_t>(1u << num_inputs), 0));

  auto add_clause = [&](std::vector<int> const& clause) { encoding.base_clauses.push_back(clause); };

  for (int node = 0; node < encoding.total_nodes; ++node) {
    for (int assignment = 0; assignment < (1 << num_inputs); ++assignment) {
      encoding.value_vars[node][assignment] = pool.new_var();
    }
  }

  for (int input = 0; input < num_inputs; ++input) {
    for (int t = 0; t < (1 << num_inputs); ++t) {
      bool bit = ((t >> input) & 1) != 0;
      add_clause({lit_for(encoding.value_vars[input][t], bit)});
    }
  }

  encoding.type_vars.resize(num_gates);
  for (int gate = 0; gate < num_gates; ++gate) {
    for (int i = 0; i < 4; ++i) {
      encoding.type_vars[gate][i] = pool.new_var();
    }
  }

  encoding.predecessor_vars.resize(num_gates);
  for (int gate = 0; gate < num_gates; ++gate) {
    int const max_pred_node = num_inputs + gate;
    std::vector<int> onehot;
    for (int p = 0; p < max_pred_node; ++p) {
      for (int q = p + 1; q < max_pred_node; ++q) {
        int pred_var = pool.new_var();
        encoding.predecessor_vars[gate].push_back({p, q, pred_var});
        onehot.push_back(pred_var);
      }
    }
    if (!onehot.empty()) {
      add_clause(onehot);
      for (size_t i = 0; i < onehot.size(); ++i) {
        for (size_t j = i + 1; j < onehot.size(); ++j) {
          add_clause({-onehot[i], -onehot[j]});
        }
      }
    }
  }

  encoding.output_select.assign(
      num_outputs, std::vector<std::array<int, 2>>(encoding.total_nodes, {0, 0}));
  for (int output = 0; output < num_outputs; ++output) {
    std::vector<int> onehot;
    for (int node = 0; node < encoding.total_nodes; ++node) {
      encoding.output_select[output][node][0] = pool.new_var();
      encoding.output_select[output][node][1] = pool.new_var();
      onehot.push_back(encoding.output_select[output][node][0]);
      onehot.push_back(encoding.output_select[output][node][1]);
    }
    add_clause(onehot);
    for (size_t i = 0; i < onehot.size(); ++i) {
      for (size_t j = i + 1; j < onehot.size(); ++j) {
        add_clause({-onehot[i], -onehot[j]});
      }
    }
  }

  for (int gate = 0; gate < num_gates; ++gate) {
    int const gate_node = num_inputs + gate;
    for (auto const& [p, q, pred_var] : encoding.predecessor_vars[gate]) {
      for (int t = 0; t < (1 << num_inputs); ++t) {
        int gate_value = encoding.value_vars[gate_node][t];
        int p_value = encoding.value_vars[p][t];
        int q_value = encoding.value_vars[q][t];

        for (int b = 0; b <= 1; ++b) {
          for (int c = 0; c <= 1; ++c) {
            int idx = b + 2 * c;
            int type_var = encoding.type_vars[gate][idx];
            int p_lit = b ? p_value : -p_value;
            int q_lit = c ? q_value : -q_value;
            add_clause({-pred_var, -p_lit, -q_lit, -type_var, gate_value});
            add_clause({-pred_var, -p_lit, -q_lit, type_var, -gate_value});
          }
        }
      }
    }
  }

  encoding.next_var = pool.next_var;
  return encoding;
}

std::optional<GroupedAttemptResult> solve_grouped_any(
    TemplateEncoding const& encoding,
    std::vector<std::vector<std::string>> const& windows,
    int64_t time_limit_ms) {
  if (windows.empty()) {
    return std::nullopt;
  }

  KissatSolver solver;
  KissatTimeout timeout{std::chrono::steady_clock::now(), time_limit_ms};
  kissat_set_terminate(solver.solver, &timeout, kissat_terminate_cb);

  for (auto const& clause : encoding.base_clauses) {
    solver.add_clause(clause);
  }

  VarPool selector_pool;
  selector_pool.next_var = encoding.next_var;
  std::vector<int> selectors;
  selectors.reserve(windows.size());
  for (size_t window = 0; window < windows.size(); ++window) {
    selectors.push_back(selector_pool.new_var());
  }
  add_exactly_one(solver, selectors);

  for (size_t window = 0; window < windows.size(); ++window) {
    auto const& outs = windows[window];
    for (int output = 0; output < encoding.num_outputs; ++output) {
      for (int t = 0; t < (1 << encoding.num_inputs); ++t) {
        char want = outs[output][t];
        if (want == '?') {
          continue;
        }
        bool out_bit = want == '1';
        for (int node = 0; node < encoding.total_nodes; ++node) {
          solver.add_clause({-selectors[window],
                             -encoding.output_select[output][node][0],
                             lit_for(encoding.value_vars[node][t], out_bit)});
          solver.add_clause({-selectors[window],
                             -encoding.output_select[output][node][1],
                             lit_for(encoding.value_vars[node][t], !out_bit)});
        }
      }
    }
  }

  int const res = solver.solve();
  if (res != 10) {
    return std::nullopt;
  }

  size_t selected_window = windows.size();
  for (size_t i = 0; i < selectors.size(); ++i) {
    if (solver.value(selectors[i]) > 0) {
      selected_window = i;
      break;
    }
  }
  if (selected_window == windows.size()) {
    return std::nullopt;
  }

  SynthCircuit circuit;
  circuit.nInputs = encoding.num_inputs;
  circuit.nOutputs = encoding.num_outputs;
  circuit.gates.resize(encoding.num_gates);
  circuit.out_node.resize(encoding.num_outputs, -1);
  circuit.out_neg.resize(encoding.num_outputs, false);

  for (int gate = 0; gate < encoding.num_gates; ++gate) {
    int chosen_p = -1;
    int chosen_q = -1;
    for (auto const& [p, q, pred_var] : encoding.predecessor_vars[gate]) {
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
      if (solver.value(encoding.type_vars[gate][i]) > 0) {
        tt4 |= static_cast<uint8_t>(1u << i);
      }
    }
    circuit.gates[gate] = Gate2Lut{chosen_p, chosen_q, tt4};
  }

  for (int output = 0; output < encoding.num_outputs; ++output) {
    for (int node = 0; node < encoding.total_nodes; ++node) {
      if (solver.value(encoding.output_select[output][node][0]) > 0) {
        circuit.out_node[output] = node;
        circuit.out_neg[output] = false;
        break;
      }
      if (solver.value(encoding.output_select[output][node][1]) > 0) {
        circuit.out_node[output] = node;
        circuit.out_neg[output] = true;
        break;
      }
    }
    if (circuit.out_node[output] < 0) {
      return std::nullopt;
    }
  }

  GroupedAttemptResult result;
  result.selected_window = selected_window;
  result.circuit = std::move(circuit);
  result.stats.variables = selector_pool.next_var - 1;
  result.stats.clauses = solver.clause_count;
  result.stats.relevant_assignments = 1 << encoding.num_inputs;
  result.stats.group_windows = static_cast<int>(windows.size());
  return result;
}

kitty::dynamic_truth_table tt2_from_tt4(uint8_t tt4) {
  kitty::dynamic_truth_table tt(2);
  for (int idx = 0; idx < 4; ++idx) {
    if ((tt4 >> idx) & 1u) {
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

SmallSynthResult build_klut_from_synth(SynthCircuit const& circuit) {
  mockturtle::klut_network ntk;
  std::vector<mockturtle::klut_network::signal> node_signals;
  node_signals.reserve(circuit.nInputs + circuit.gates.size());

  for (int i = 0; i < circuit.nInputs; ++i) {
    node_signals.push_back(ntk.create_pi());
  }

  for (auto const& gate : circuit.gates) {
    auto signal = ntk.create_node({node_signals.at(gate.in1), node_signals.at(gate.in2)},
                                  tt2_from_tt4(gate.tt4));
    node_signals.push_back(signal);
  }

  SmallSynthResult result;
  result.cost = static_cast<int>(circuit.gates.size());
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

bool validate_group(std::vector<std::vector<TruthTableWithDontCare>> const& windows,
                    int& nInputs,
                    int& nOutputs) {
  if (windows.empty() || windows.front().empty()) {
    return false;
  }
  nOutputs = static_cast<int>(windows.front().size());
  nInputs = windows.front().front().value.num_vars();
  for (auto const& window : windows) {
    if (static_cast<int>(window.size()) != nOutputs) {
      return false;
    }
    for (auto const& output : window) {
      if (output.value.num_vars() != nInputs) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

GroupedSynthTemplate::GroupedSynthTemplate(int num_inputs, int num_outputs, int num_gates)
    : num_inputs_(num_inputs), num_outputs_(num_outputs), num_gates_(num_gates) {}

std::optional<GroupedSynthResult> GroupedSynthTemplate::solve_any(
    std::vector<std::vector<TruthTableWithDontCare>> const& windows,
    int time_limit_ms) const {
  int nInputs = 0;
  int nOutputs = 0;
  if (!validate_group(windows, nInputs, nOutputs)) {
    return std::nullopt;
  }
  if (nInputs != num_inputs_ || nOutputs != num_outputs_) {
    return std::nullopt;
  }

  std::vector<std::vector<std::string>> constraints;
  constraints.reserve(windows.size());
  for (auto const& window : windows) {
    std::vector<std::string> one_window;
    one_window.reserve(window.size());
    for (auto const& output : window) {
      one_window.push_back(to_constraint_string(output));
    }
    constraints.push_back(std::move(one_window));
  }

  auto encoding = build_template_encoding(num_inputs_, num_outputs_, num_gates_);
  auto solved = solve_grouped_any(encoding, constraints, time_limit_ms);
  if (!solved) {
    return std::nullopt;
  }

  GroupedSynthResult result;
  result.window_index = solved->selected_window;
  result.gate_count = num_gates_;
  result.sat_stats = solved->stats;
  result.synth = build_klut_from_synth(solved->circuit);
  result.synth.sat_stats = result.sat_stats;
  return result;
}

std::optional<GroupedSynthResult> grouped_small_synth_kissat_any(
    std::vector<std::vector<TruthTableWithDontCare>> const& windows,
    int max_cost,
    int time_limit_ms) {
  int nInputs = 0;
  int nOutputs = 0;
  if (!validate_group(windows, nInputs, nOutputs)) {
    return std::nullopt;
  }
  if (nInputs <= 0 || max_cost <= 0) {
    return std::nullopt;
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

    GroupedSynthTemplate templ(nInputs, nOutputs, gates);
    auto result = templ.solve_any(windows, static_cast<int>(remaining));
    if (result) {
      return result;
    }
  }

  return std::nullopt;
}

}  // namespace thesis
