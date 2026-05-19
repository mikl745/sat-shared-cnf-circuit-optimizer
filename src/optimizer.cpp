#include "thesis/optimizer.hpp"

#include "thesis/cut_enum.hpp"
#include "thesis/equiv.hpp"
#include "thesis/normalize.hpp"
#include "thesis/sat_kissat.hpp"
#include "thesis/smallsynth.hpp"

#include <kitty/constructors.hpp>
#include <kitty/operations.hpp>
#include <mockturtle/algorithms/cleanup.hpp>
#include <mockturtle/views/topo_view.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <functional>
#include <iostream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace thesis {
namespace {

struct Subcircuit {
  struct BoundarySignal {
    mockturtle::klut_network::node node{};
    bool inverted = false;
  };

  std::vector<BoundarySignal> inputs;
  std::vector<mockturtle::klut_network::node> gates;
  std::vector<BoundarySignal> outputs;
  int cost = 0;
};

struct RankedSubcircuit {
  Subcircuit subcircuit;
  int score = 0;
};

bool matches_window_filters(Subcircuit const& subcircuit, Options const& opts) {
  if (opts.only_window_inputs.has_value() &&
      static_cast<int>(subcircuit.inputs.size()) != *opts.only_window_inputs) {
    return false;
  }
  if (opts.only_window_cost.has_value() && subcircuit.cost != *opts.only_window_cost) {
    return false;
  }
  if (opts.only_window_outputs.has_value() &&
      static_cast<int>(subcircuit.outputs.size()) != *opts.only_window_outputs) {
    return false;
  }
  return true;
}

int score_subcircuit(Subcircuit const& subcircuit) {
  int const cost = subcircuit.cost;
  int const outputs = static_cast<int>(subcircuit.outputs.size());
  int const inputs = static_cast<int>(subcircuit.inputs.size());
  int const gates = static_cast<int>(subcircuit.gates.size());
  int const internal_slack = std::max(0, gates - outputs);
  return 100 * cost + 18 * outputs + 8 * internal_slack - 6 * inputs;
}

using Fanouts = std::unordered_map<mockturtle::klut_network::node, std::vector<mockturtle::klut_network::node>>;
using CutKey = std::vector<uint32_t>;

struct VectorHash {
  std::size_t operator()(CutKey const& key) const {
    std::size_t seed = 0;
    for (auto value : key) {
      seed ^= static_cast<std::size_t>(value) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
    }
    return seed;
  }
};

using CutNodeHashMap =
    std::unordered_map<CutKey, std::unordered_set<uint32_t>, VectorHash>;

struct CnfBuilder {
  int next_var = 1;
  std::vector<std::vector<int>> cnf;

  int new_var() { return next_var++; }
  void add_clause(std::vector<int> clause) { cnf.push_back(std::move(clause)); }
  void add_unit(int lit) { cnf.push_back({lit}); }
};

int lit_from_signal(int var, bool is_complemented, bool desired_value) {
  int signal_true_lit = is_complemented ? -var : var;
  return desired_value ? signal_true_lit : -signal_true_lit;
}

void encode_lut_node(CnfBuilder& builder, int out_var, std::vector<int> const& child_vars,
                     std::vector<bool> const& child_compl,
                     kitty::dynamic_truth_table const& func) {
  int k = static_cast<int>(child_vars.size());
  if (k == 0) {
    bool value = !kitty::is_const0(func);
    builder.add_unit(value ? out_var : -out_var);
    return;
  }

  uint64_t assignments = 1ull << k;
  for (uint64_t mask = 0; mask < assignments; ++mask) {
    bool output = kitty::get_bit(func, static_cast<uint32_t>(mask));
    std::unordered_map<int, bool> required_values;
    bool consistent = true;
    for (int i = 0; i < k; ++i) {
      bool desired_signal_value = ((mask >> i) & 1u) != 0u;
      bool desired_base_value = child_compl[i] ? !desired_signal_value : desired_signal_value;
      auto [it, inserted] = required_values.emplace(child_vars[i], desired_base_value);
      if (!inserted && it->second != desired_base_value) {
        consistent = false;
        break;
      }
    }
    if (!consistent) {
      continue;
    }

    std::vector<int> clause;
    clause.reserve(required_values.size() + 1);
    for (auto const& [var, desired_base_value] : required_values) {
      clause.push_back(desired_base_value ? -var : var);
    }
    clause.push_back(output ? out_var : -out_var);
    builder.add_clause(std::move(clause));
  }
}

struct EncodedNetwork {
  std::vector<std::vector<int>> cnf;
  std::unordered_map<mockturtle::klut_network::node, int> node_var;
};

Fanouts build_fanouts(mockturtle::klut_network const& ntk) {
  Fanouts fanouts;
  ntk.foreach_node([&](auto node) {
    if (ntk.is_constant(node)) {
      return;
    }
    ntk.foreach_fanin(node, [&](auto const& fanin) { fanouts[ntk.get_node(fanin)].push_back(node); });
  });
  return fanouts;
}

CutKey make_cut_key(mockturtle::klut_network const& ntk, Cut const& cut) {
  CutKey key;
  key.reserve(cut.size());
  for (auto const& signal : cut) {
    key.push_back(ntk.node_to_index(ntk.get_node(signal)));
  }
  std::sort(key.begin(), key.end());
  return key;
}

bool is_subset(CutKey const& lhs, CutKey const& rhs) {
  return std::includes(rhs.begin(), rhs.end(), lhs.begin(), lhs.end());
}

std::vector<CutKey> enumerate_subcuts(CutKey const& cut) {
  std::vector<CutKey> result;
  uint64_t total = 1ull << cut.size();
  result.reserve(static_cast<size_t>(total));
  for (uint64_t mask = 0; mask < total; ++mask) {
    CutKey subcut;
    for (size_t i = 0; i < cut.size(); ++i) {
      if ((mask >> i) & 1ull) {
        subcut.push_back(cut[i]);
      }
    }
    result.push_back(std::move(subcut));
  }
  return result;
}

bool is_nested_cut(CutKey const& cut1, CutKey const& cut2, CutNodeHashMap const& cut_nodes) {
  auto subcuts = enumerate_subcuts(cut2);
  for (auto gate_index : cut1) {
    bool covered = false;
    for (auto const& subcut : subcuts) {
      auto it = cut_nodes.find(subcut);
      if (it == cut_nodes.end()) {
        continue;
      }
      if (it->second.count(gate_index)) {
        covered = true;
        break;
      }
    }
    if (!covered) {
      return false;
    }
  }
  return true;
}

std::vector<CutKey> collect_good_cuts(CutNodeHashMap& cut_nodes, int max_subcircuit_size,
                                      bool verbose) {
  std::vector<CutKey> cuts;
  cuts.reserve(cut_nodes.size());
  for (auto const& [cut, _] : cut_nodes) {
    cuts.push_back(cut);
  }

  std::sort(cuts.begin(), cuts.end(),
            [](CutKey const& a, CutKey const& b) {
              if (a.size() != b.size()) {
                return a.size() < b.size();
              }
              return a < b;
            });

  std::vector<CutKey> good_cuts;
  std::unordered_set<CutKey, VectorHash> removed;

  for (size_t i = 0; i < cuts.size(); ++i) {
    auto const& cut = cuts[i];
    bool is_removed = false;

    for (auto const& subcut : enumerate_subcuts(cut)) {
      if (removed.count(subcut)) {
        is_removed = true;
        break;
      }
    }
    if (is_removed) {
      removed.insert(cut);
      continue;
    }

    for (auto const& prev_cut : good_cuts) {
      if (is_nested_cut(cut, prev_cut, cut_nodes)) {
        is_removed = true;
        break;
      }
    }
    if (is_removed) {
      removed.insert(cut);
      continue;
    }

    for (size_t j = i + 1; j < cuts.size(); ++j) {
      auto const& next_cut = cuts[j];
      if (next_cut.size() > cut.size()) {
        break;
      }
      if (is_nested_cut(cut, next_cut, cut_nodes)) {
        is_removed = true;
        break;
      }
    }
    if (is_removed) {
      removed.insert(cut);
      continue;
    }

    good_cuts.push_back(cut);
  }

  if (verbose) {
    std::cout << "Cut filtering: kept " << good_cuts.size()
              << " of " << cuts.size() << " aggregated cuts\n";
  }

  for (auto const& cut : good_cuts) {
    for (auto const& subcut : enumerate_subcuts(cut)) {
      auto it = cut_nodes.find(subcut);
      if (it == cut_nodes.end()) {
        continue;
      }
      cut_nodes[cut].insert(it->second.begin(), it->second.end());
    }
  }

  std::vector<CutKey> filtered;
  for (auto const& cut : good_cuts) {
    if (cut.size() > 1 && static_cast<int>(cut.size()) <= max_subcircuit_size) {
      filtered.push_back(cut);
    }
  }
  return filtered;
}

std::vector<Subcircuit> build_subcircuits(mockturtle::klut_network const& ntk,
                                          Fanouts const& fanouts,
                                          CutNodeHashMap const& cut_nodes,
                                          std::vector<CutKey> const& cuts) {
  std::unordered_map<mockturtle::klut_network::node, int> topo_pos;
  int pos = 0;
  ntk.foreach_node([&](auto node) { topo_pos[node] = pos++; });

  std::unordered_set<mockturtle::klut_network::node> po_nodes;
  ntk.foreach_po([&](auto const& po) { po_nodes.insert(ntk.get_node(po)); });

  std::vector<Subcircuit> subcircuits;
  subcircuits.reserve(cuts.size());

  for (auto const& cut_key : cuts) {
    std::unordered_set<mockturtle::klut_network::node> input_nodes;
    std::vector<Subcircuit::BoundarySignal> inputs;
    inputs.reserve(cut_key.size());
    for (auto index : cut_key) {
      auto node = ntk.index_to_node(index);
      input_nodes.insert(node);
      inputs.push_back({node, false});
    }

    auto nodes_it = cut_nodes.find(cut_key);
    if (nodes_it == cut_nodes.end()) {
      continue;
    }

    std::vector<mockturtle::klut_network::node> ordered_nodes;
    ordered_nodes.reserve(nodes_it->second.size());
    for (auto index : nodes_it->second) {
      ordered_nodes.push_back(ntk.index_to_node(index));
    }
    std::sort(ordered_nodes.begin(), ordered_nodes.end(),
              [&](auto lhs, auto rhs) { return topo_pos.at(lhs) < topo_pos.at(rhs); });

    std::unordered_set<mockturtle::klut_network::node> node_set(ordered_nodes.begin(),
                                                                ordered_nodes.end());
    std::vector<mockturtle::klut_network::node> gates;
    std::vector<Subcircuit::BoundarySignal> outputs;
    int cost = 0;

    for (auto node : ordered_nodes) {
      if (input_nodes.count(node)) {
        continue;
      }

      gates.push_back(node);
      if (ntk.fanin_size(node) > 1) {
        ++cost;
      }

      bool is_output = po_nodes.count(node) != 0;
      if (!is_output) {
        auto fanout_it = fanouts.find(node);
        if (fanout_it != fanouts.end()) {
          for (auto user : fanout_it->second) {
            if (!node_set.count(user)) {
              is_output = true;
              break;
            }
          }
        }
      }
      if (is_output) {
        outputs.push_back({node, false});
      }
    }

    if (!outputs.empty()) {
      subcircuits.push_back(Subcircuit{
          std::move(inputs),
          std::move(gates),
          std::move(outputs),
          cost,
      });
    }
  }

  return subcircuits;
}

std::vector<Subcircuit> order_subcircuits(std::vector<Subcircuit> subcircuits, Options const& opts,
                                          int& skipped_by_ranking_limit) {
  if (opts.window_selection == "score") {
    std::vector<RankedSubcircuit> ranked;
    ranked.reserve(subcircuits.size());
    for (auto& subcircuit : subcircuits) {
      int const score = score_subcircuit(subcircuit);
      ranked.push_back({std::move(subcircuit), score});
    }
    std::sort(ranked.begin(), ranked.end(),
              [](RankedSubcircuit const& lhs, RankedSubcircuit const& rhs) {
                if (lhs.score != rhs.score) {
                  return lhs.score > rhs.score;
                }
                if (lhs.subcircuit.cost != rhs.subcircuit.cost) {
                  return lhs.subcircuit.cost > rhs.subcircuit.cost;
                }
                if (lhs.subcircuit.outputs.size() != rhs.subcircuit.outputs.size()) {
                  return lhs.subcircuit.outputs.size() > rhs.subcircuit.outputs.size();
                }
                return lhs.subcircuit.inputs.size() < rhs.subcircuit.inputs.size();
              });

    if (opts.max_windows_per_pass > 0 &&
        static_cast<int>(ranked.size()) > opts.max_windows_per_pass) {
      skipped_by_ranking_limit += static_cast<int>(ranked.size()) - opts.max_windows_per_pass;
      ranked.resize(opts.max_windows_per_pass);
    }

    std::vector<Subcircuit> ordered;
    ordered.reserve(ranked.size());
    for (auto& entry : ranked) {
      ordered.push_back(std::move(entry.subcircuit));
    }
    return ordered;
  }

  std::sort(subcircuits.begin(), subcircuits.end(),
            [](Subcircuit const& lhs, Subcircuit const& rhs) {
              if (lhs.cost != rhs.cost) {
                return lhs.cost > rhs.cost;
              }
              if (lhs.outputs.size() != rhs.outputs.size()) {
                return lhs.outputs.size() > rhs.outputs.size();
              }
              if (lhs.inputs.size() != rhs.inputs.size()) {
                return lhs.inputs.size() > rhs.inputs.size();
              }
              return lhs.gates.size() > rhs.gates.size();
            });
  return subcircuits;
}

CutNodeHashMap aggregate_cuts(mockturtle::klut_network const& ntk, CutsByNode const& cuts_by_node) {
  CutNodeHashMap cut_nodes;
  for (auto const& [node, cuts] : cuts_by_node) {
    for (auto const& cut : cuts) {
      cut_nodes[make_cut_key(ntk, cut)].insert(ntk.node_to_index(node));
    }
  }
  return cut_nodes;
}

void collect_signal_tts(mockturtle::klut_network const& ntk,
                        std::unordered_map<mockturtle::klut_network::node, kitty::dynamic_truth_table>& truth_tables,
                        mockturtle::klut_network::node node,
                        std::vector<kitty::dynamic_truth_table>& fanin_tts) {
  fanin_tts.clear();
  fanin_tts.reserve(ntk.fanin_size(node));
  ntk.foreach_fanin(node, [&](auto const& fanin) {
    auto tt = truth_tables.at(ntk.get_node(fanin));
    if (ntk.is_complemented(fanin)) {
      tt = ~tt;
    }
    fanin_tts.push_back(std::move(tt));
  });
}

std::unordered_map<mockturtle::klut_network::node, kitty::dynamic_truth_table> initialize_input_tts(
    mockturtle::klut_network const& ntk, std::vector<Subcircuit::BoundarySignal> const& inputs) {
  int num_vars = static_cast<int>(inputs.size());
  std::unordered_map<mockturtle::klut_network::node, kitty::dynamic_truth_table> truth_tables;
  truth_tables.reserve(inputs.size());

  for (int i = 0; i < num_vars; ++i) {
    kitty::dynamic_truth_table var_tt(num_vars);
    kitty::create_nth_var(var_tt, i);
    if (inputs[i].inverted) {
      var_tt = ~var_tt;
    }
    truth_tables.emplace(inputs[i].node, std::move(var_tt));
  }

  return truth_tables;
}

std::vector<TruthTableWithDontCare> compute_truth_tables(mockturtle::klut_network const& ntk,
                                                         Subcircuit const& sc) {
  auto truth_tables = initialize_input_tts(ntk, sc.inputs);
  std::vector<kitty::dynamic_truth_table> fanin_tts;

  for (auto node : sc.gates) {
    collect_signal_tts(ntk, truth_tables, node, fanin_tts);
    auto composed = kitty::compose_truth_table(ntk.node_function(node), fanin_tts);
    truth_tables.emplace(node, std::move(composed));
  }

  std::vector<TruthTableWithDontCare> outputs;
  outputs.reserve(sc.outputs.size());
  for (auto const& output : sc.outputs) {
    auto tt = truth_tables.at(output.node);
    if (output.inverted) {
      tt = ~tt;
    }
    outputs.push_back({std::move(tt), std::nullopt});
  }
  return outputs;
}

EncodedNetwork encode_network_for_sat(mockturtle::klut_network const& ntk) {
  mockturtle::topo_view topo{ntk};
  CnfBuilder builder;
  EncodedNetwork encoded;
  encoded.node_var.reserve(topo.size());

  auto const0_node = topo.get_node(topo.get_constant(false));
  auto const1_node = topo.get_node(topo.get_constant(true));
  encoded.node_var[const0_node] = builder.new_var();
  builder.add_unit(-encoded.node_var.at(const0_node));
  if (const1_node != const0_node) {
    encoded.node_var[const1_node] = builder.new_var();
    builder.add_unit(encoded.node_var.at(const1_node));
  }

  topo.foreach_pi([&](auto const& pi) {
    encoded.node_var[topo.get_node(pi)] = builder.new_var();
  });

  topo.foreach_node([&](auto node) {
    if (topo.is_constant(node) || topo.is_pi(node)) {
      return;
    }

    int var = builder.new_var();
    encoded.node_var[node] = var;

    std::vector<int> child_vars;
    std::vector<bool> child_compl;
    child_vars.reserve(topo.fanin_size(node));
    child_compl.reserve(topo.fanin_size(node));
    topo.foreach_fanin(node, [&](auto const& signal) {
      child_vars.push_back(encoded.node_var.at(topo.get_node(signal)));
      child_compl.push_back(topo.is_complemented(signal));
    });

    encode_lut_node(builder, var, child_vars, child_compl, topo.node_function(node));
  });

  encoded.cnf = std::move(builder.cnf);
  return encoded;
}

bool apply_exact_dont_cares(mockturtle::klut_network const& ntk, Subcircuit const& sc,
                            std::vector<TruthTableWithDontCare>& outputs_tt,
                            EncodedNetwork const& encoded_network,
                            std::function<int()> const& remaining_time_ms) {
  if (sc.inputs.empty() || outputs_tt.empty()) {
    return true;
  }

  int const num_local_inputs = static_cast<int>(sc.inputs.size());
  kitty::dynamic_truth_table care_mask(num_local_inputs);

  uint64_t const assignment_count = 1ull << num_local_inputs;
  for (uint64_t assignment = 0; assignment < assignment_count; ++assignment) {
    int const remaining_ms = remaining_time_ms();
    if (remaining_ms == 0) {
      return false;
    }
    uint64_t const assignments_left = assignment_count - assignment;
    int const timeout_ms =
        remaining_ms > 0 ? std::max(1, remaining_ms / static_cast<int>(assignments_left)) : 0;
    auto cnf = encoded_network.cnf;
    for (int i = 0; i < num_local_inputs; ++i) {
      auto const signal = sc.inputs[i];
      int node_var = encoded_network.node_var.at(signal.node);
      bool desired = ((assignment >> i) & 1u) != 0u;
      if (signal.inverted) {
        desired = !desired;
      }
      cnf.push_back({desired ? node_var : -node_var});
    }
    auto const sat = solve_cnf_kissat(cnf, timeout_ms > 0 ? timeout_ms : 0);
    if (sat.timed_out) {
      return false;
    }
    if (sat.satisfiable) {
      kitty::set_bit(care_mask, static_cast<uint32_t>(assignment));
    }
  }

  for (auto& output_tt : outputs_tt) {
    output_tt.care_mask = care_mask;
  }
  return true;
}

struct OutputBinding {
  bool from_filtered = false;
  size_t index = 0;
  bool invert = false;
  Subcircuit::BoundarySignal direct = {};
};

std::vector<OutputBinding> analyze_outputs(mockturtle::klut_network const& ntk, Subcircuit const& sc,
                                           std::vector<TruthTableWithDontCare> const& outputs_tt,
                                           std::vector<Subcircuit::BoundarySignal>& filtered_outputs,
                                           std::vector<TruthTableWithDontCare>& filtered_tt) {
  auto input_tts = initialize_input_tts(ntk, sc.inputs);
  std::vector<kitty::dynamic_truth_table> unique_patterns;
  std::vector<OutputBinding> bindings(sc.outputs.size());

  for (size_t i = 0; i < sc.outputs.size(); ++i) {
    bool matched = false;

    for (auto const& input : sc.inputs) {
      auto const& in_tt = input_tts.at(input.node);
      if (outputs_tt[i].value == in_tt) {
        bindings[i].direct = input;
        bindings[i].invert = false;
        matched = true;
        break;
      }
      if (outputs_tt[i].value == ~in_tt) {
        bindings[i].direct = input;
        bindings[i].invert = true;
        matched = true;
        break;
      }
    }
    if (matched) {
      continue;
    }

    for (size_t j = 0; j < unique_patterns.size(); ++j) {
      if (outputs_tt[i].value == unique_patterns[j]) {
        bindings[i].from_filtered = true;
        bindings[i].index = j;
        bindings[i].invert = false;
        matched = true;
        break;
      }
      if (outputs_tt[i].value == ~unique_patterns[j]) {
        bindings[i].from_filtered = true;
        bindings[i].index = j;
        bindings[i].invert = true;
        matched = true;
        break;
      }
    }
    if (matched) {
      continue;
    }

    bindings[i].from_filtered = true;
    bindings[i].index = filtered_tt.size();
    bindings[i].invert = false;
    filtered_outputs.push_back(sc.outputs[i]);
    filtered_tt.push_back(outputs_tt[i]);
    unique_patterns.push_back(outputs_tt[i].value);
  }

  return bindings;
}

mockturtle::klut_network::signal resolve_binding(
    mockturtle::klut_network& ntk, OutputBinding const& binding,
    std::vector<mockturtle::klut_network::signal> const& filtered_signals) {
  auto signal = binding.from_filtered ? filtered_signals.at(binding.index)
                                      : ntk.make_signal(binding.direct.node);
  if (!binding.from_filtered && binding.direct.inverted) {
    signal = ntk.create_not(signal);
  }
  if (binding.invert) {
    signal = ntk.create_not(signal);
  }
  return signal;
}

std::vector<TruthTableWithDontCare> compute_network_truth_tables(
    mockturtle::klut_network const& ntk) {
  mockturtle::topo_view topo{ntk};
  int num_vars = static_cast<int>(ntk.num_pis());
  std::unordered_map<mockturtle::klut_network::node, kitty::dynamic_truth_table> truth_tables;
  truth_tables.reserve(topo.size());

  auto const0_node = topo.get_node(topo.get_constant(false));
  auto const1_node = topo.get_node(topo.get_constant(true));
  truth_tables.emplace(const0_node, kitty::dynamic_truth_table(num_vars));
  kitty::dynamic_truth_table const1_tt(num_vars);
  if (num_vars == 0) {
    // unreachable in current flow
  } else {
    for (uint64_t i = 0; i < (1ull << num_vars); ++i) {
      kitty::set_bit(const1_tt, static_cast<uint32_t>(i));
    }
  }
  if (const1_node != const0_node) {
    truth_tables.emplace(const1_node, const1_tt);
  }

  int pi_index = 0;
  topo.foreach_pi([&](auto const& pi) {
    kitty::dynamic_truth_table var_tt(num_vars);
    kitty::create_nth_var(var_tt, pi_index++);
    truth_tables.emplace(topo.get_node(pi), std::move(var_tt));
  });

  topo.foreach_node([&](auto node) {
    if (topo.is_constant(node) || topo.is_pi(node)) {
      return;
    }
    std::vector<kitty::dynamic_truth_table> fanin_tts;
    fanin_tts.reserve(topo.fanin_size(node));
    topo.foreach_fanin(node, [&](auto const& fanin) {
      auto tt = truth_tables.at(topo.get_node(fanin));
      if (topo.is_complemented(fanin)) {
        tt = ~tt;
      }
      fanin_tts.push_back(std::move(tt));
    });
    auto composed = kitty::compose_truth_table(topo.node_function(node), fanin_tts);
    truth_tables.emplace(node, std::move(composed));
  });

  std::vector<TruthTableWithDontCare> outputs;
  outputs.reserve(topo.num_pos());
  topo.foreach_po([&](auto const& po) {
    auto tt = truth_tables.at(topo.get_node(po));
    if (topo.is_complemented(po)) {
      tt = ~tt;
    }
    outputs.push_back({std::move(tt), std::nullopt});
  });
  return outputs;
}

std::vector<mockturtle::klut_network::signal> materialize_replacement(
    mockturtle::klut_network& ntk, SmallSynthResult const& replacement,
    std::vector<mockturtle::klut_network::signal> const& cut_inputs) {
  std::unordered_map<mockturtle::klut_network::node, mockturtle::klut_network::signal> node_map;
  node_map[replacement.ntk.get_constant(false)] = ntk.get_constant(false);
  node_map[replacement.ntk.get_constant(true)] = ntk.get_constant(true);

  int pi_index = 0;
  replacement.ntk.foreach_pi([&](auto const& pi) {
    node_map[replacement.ntk.get_node(pi)] = cut_inputs.at(pi_index++);
  });

  replacement.ntk.foreach_node([&](auto node) {
    if (replacement.ntk.is_constant(node) || replacement.ntk.is_pi(node)) {
      return;
    }

    std::vector<mockturtle::klut_network::signal> children;
    children.reserve(replacement.ntk.fanin_size(node));
    replacement.ntk.foreach_fanin(node, [&](auto const& fanin) {
      auto child = node_map.at(replacement.ntk.get_node(fanin));
      if (replacement.ntk.is_complemented(fanin)) {
        child = ntk.create_not(child);
      }
      children.push_back(child);
    });

    node_map[node] = ntk.create_node(children, replacement.ntk.node_function(node));
  });

  std::vector<mockturtle::klut_network::signal> mapped_outputs;
  mapped_outputs.reserve(replacement.outputs.size());
  for (auto const& output : replacement.outputs) {
    auto mapped = node_map.at(replacement.ntk.get_node(output));
    if (replacement.ntk.is_complemented(output)) {
      mapped = ntk.create_not(mapped);
    }
    mapped_outputs.push_back(mapped);
  }
  return mapped_outputs;
}

std::optional<mockturtle::klut_network> apply_replacement_atomically(
    mockturtle::klut_network const& ntk, Subcircuit const& subcircuit,
    std::vector<OutputBinding> const& output_bindings, SmallSynthResult const& replacement) {
  mockturtle::topo_view topo{ntk};
  mockturtle::klut_network rebuilt;

  std::unordered_map<mockturtle::klut_network::node, mockturtle::klut_network::signal> old_to_new;
  old_to_new.reserve(topo.size());
  old_to_new[topo.get_node(topo.get_constant(false))] = rebuilt.get_constant(false);
  old_to_new[topo.get_node(topo.get_constant(true))] = rebuilt.get_constant(true);

  topo.foreach_pi([&](auto const& pi) {
    auto mapped = rebuilt.create_pi();
    old_to_new[topo.get_node(pi)] = mapped;
  });

  std::unordered_set<mockturtle::klut_network::node> boundary_outputs;
  boundary_outputs.reserve(subcircuit.outputs.size());
  for (auto const& output : subcircuit.outputs) {
    boundary_outputs.insert(output.node);
  }
  std::unordered_set<mockturtle::klut_network::node> subcircuit_nodes(subcircuit.gates.begin(),
                                                                      subcircuit.gates.end());

  bool replacement_inserted = false;
  std::function<std::optional<mockturtle::klut_network::signal>(mockturtle::klut_network::signal const&)>
      map_signal;
  std::function<std::optional<mockturtle::klut_network::signal>(mockturtle::klut_network::node const&)>
      map_node;

  auto try_insert_replacement = [&]() -> bool {
    if (replacement_inserted) {
      return true;
    }

    std::vector<mockturtle::klut_network::signal> cut_inputs;
    cut_inputs.reserve(subcircuit.inputs.size());
    for (auto const& input : subcircuit.inputs) {
      auto mapped = map_node(input.node);
      if (!mapped.has_value()) {
        return false;
      }
      auto cut_input = *mapped;
      if (input.inverted) {
        cut_input = rebuilt.create_not(cut_input);
      }
      cut_inputs.push_back(cut_input);
    }

    auto mapped_outputs = materialize_replacement(rebuilt, replacement, cut_inputs);
    if (mapped_outputs.size() != replacement.outputs.size()) {
      return false;
    }

    for (size_t i = 0; i < subcircuit.outputs.size(); ++i) {
      old_to_new[subcircuit.outputs[i].node] =
          resolve_binding(rebuilt, output_bindings[i], mapped_outputs);
    }
    replacement_inserted = true;
    return true;
  };

  map_node = [&](auto const& node) -> std::optional<mockturtle::klut_network::signal> {
    auto it = old_to_new.find(node);
    if (it != old_to_new.end()) {
      return it->second;
    }
    if (boundary_outputs.count(node) != 0) {
      if (!try_insert_replacement()) {
        return std::nullopt;
      }
      auto replaced = old_to_new.find(node);
      if (replaced == old_to_new.end()) {
        return std::nullopt;
      }
      return replaced->second;
    }
    if (subcircuit_nodes.count(node) != 0) {
      return std::nullopt;
    }

    std::vector<mockturtle::klut_network::signal> children;
    children.reserve(topo.fanin_size(node));
    topo.foreach_fanin(node, [&](auto const& fanin) {
      auto mapped = map_signal(fanin);
      if (!mapped.has_value()) {
        children.clear();
        return;
      }
      children.push_back(*mapped);
    });
    if (children.size() != topo.fanin_size(node)) {
      return std::nullopt;
    }

    auto created = rebuilt.create_node(children, topo.node_function(node));
    old_to_new[node] = created;
    return created;
  };

  map_signal = [&](auto const& signal) -> std::optional<mockturtle::klut_network::signal> {
    auto mapped = map_node(topo.get_node(signal));
    if (!mapped.has_value()) {
      return std::nullopt;
    }
    auto result = *mapped;
    if (topo.is_complemented(signal)) {
      result = rebuilt.create_not(result);
    }
    return result;
  };

  uint32_t output_index = 0;
  topo.foreach_po([&](auto const& po) {
    auto mapped = map_signal(po);
    if (!mapped.has_value()) {
      throw std::runtime_error("atomic replacement output mapping failed");
    }
    rebuilt.create_po(*mapped);
    ++output_index;
  });

  return rebuilt;
}

}  // namespace

mockturtle::klut_network optimize(mockturtle::klut_network const& input, Options const& opts) {
  mockturtle::klut_network ntk = remove_not_gates(mockturtle::cleanup_dangling(input));
  mockturtle::klut_network reference_ntk = ntk;
  auto const global_start = std::chrono::steady_clock::now();
  int total_sat_attempts = 0;
  int successful_replacements = 0;
  int total_nodes_with_cuts = 0;
  int total_cuts = 0;
  int total_aggregated_cuts = 0;
  int total_candidate_subcircuits = 0;
  int skipped_small_cuts = 0;
  int skipped_small_subcircuits = 0;
  int skipped_large_subcircuits = 0;
  int skipped_trivial_outputs = 0;
  int skipped_window_filter = 0;
  int skipped_by_ranking_limit = 0;
  int sat_unsuccessful = 0;
  bool stopped_by_global_limit = false;
  bool first_improvement_recorded = false;
  std::string first_improvement_kind = "none";
  SatEncodingStats first_improvement_sat_stats;

  auto global_limit_reached = [&]() {
    if (opts.global_time_limit_sec <= 0) {
      return false;
    }
    auto const elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - global_start)
                                .count();
    return elapsed_ms >= static_cast<long long>(opts.global_time_limit_sec) * 1000;
  };

  auto remaining_global_time_ms = [&]() {
    if (opts.global_time_limit_sec <= 0) {
      return -1;
    }
    auto const elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - global_start)
                                .count();
    auto const remaining_ms =
        static_cast<long long>(opts.global_time_limit_sec) * 1000 - elapsed_ms;
    if (remaining_ms <= 0) {
      return 0;
    }
    return static_cast<int>(remaining_ms);
  };

  auto reference_equivalence_holds = [&](mockturtle::klut_network const& candidate) {
    if (reference_ntk.num_pis() > 12) {
      return true;
    }
    return equivalent_sat(reference_ntk, candidate);
  };

  if (!opts.skip_whole_network &&
      ntk.num_pis() <= static_cast<uint32_t>(opts.cut_size) &&
      ntk.num_gates() > 1 &&
      ntk.num_gates() <= static_cast<uint32_t>(opts.max_subckt_size)) {
    if (global_limit_reached()) {
      stopped_by_global_limit = true;
    } else {
      auto outputs = compute_network_truth_tables(ntk);
      ++total_sat_attempts;
      auto replacement = small_synth_kissat(outputs, static_cast<int>(ntk.num_gates()) - 1,
                                            opts.time_limit_sec * 1000);
      if (replacement) {
        ++successful_replacements;
        if (!first_improvement_recorded) {
          first_improvement_recorded = true;
          first_improvement_kind = "whole_network_sat";
          first_improvement_sat_stats = replacement->sat_stats;
        }
        ntk = remove_not_gates(mockturtle::cleanup_dangling(replacement->ntk));
      } else {
        ++sat_unsuccessful;
      }
    }
  }

  for (int pass = 0; pass < opts.passes; ++pass) {
    if (global_limit_reached()) {
      stopped_by_global_limit = true;
      break;
    }
    bool improved = false;
    auto encoded_network = encode_network_for_sat(ntk);
    auto fanouts = build_fanouts(ntk);
    auto cuts_by_node = enumerate_cuts(ntk, opts.cut_size, opts.cut_limit, opts.fanin_limit);
    total_nodes_with_cuts += static_cast<int>(cuts_by_node.size());
    auto cut_nodes = aggregate_cuts(ntk, cuts_by_node);
    total_aggregated_cuts += static_cast<int>(cut_nodes.size());
    auto good_cuts = collect_good_cuts(cut_nodes, opts.max_subckt_size, opts.verbose);
    auto subcircuits = build_subcircuits(ntk, fanouts, cut_nodes, good_cuts);
    subcircuits = order_subcircuits(std::move(subcircuits), opts, skipped_by_ranking_limit);
    total_candidate_subcircuits += static_cast<int>(subcircuits.size());

    for (auto const& [_, cuts] : cuts_by_node) {
      total_cuts += static_cast<int>(cuts.size());
    }

    for (auto const& subcircuit : subcircuits) {
      std::string phase = "start";
      try {
      if (global_limit_reached()) {
        stopped_by_global_limit = true;
        break;
      }
      if (!matches_window_filters(subcircuit, opts)) {
        ++skipped_window_filter;
        continue;
      }
      if (static_cast<int>(subcircuit.inputs.size()) <= 1) {
        ++skipped_small_cuts;
        continue;
      }
      if (subcircuit.cost <= 1) {
        ++skipped_small_subcircuits;
        continue;
      }
      if (subcircuit.cost > opts.max_subckt_size) {
        ++skipped_large_subcircuits;
        continue;
      }

      phase = "truth_tables";
      auto truth_tables = compute_truth_tables(ntk, subcircuit);
      phase = "dont_care";
      if (!apply_exact_dont_cares(ntk, subcircuit, truth_tables, encoded_network,
                                  remaining_global_time_ms)) {
        stopped_by_global_limit = true;
        break;
      }
      phase = "analyze_outputs";
      std::vector<Subcircuit::BoundarySignal> filtered_outputs;
      std::vector<TruthTableWithDontCare> filtered_tt;
      auto output_bindings =
          analyze_outputs(ntk, subcircuit, truth_tables, filtered_outputs, filtered_tt);
      if (filtered_outputs.empty()) {
        ++skipped_trivial_outputs;
        phase = "trivial_atomic_insert";
        auto maybe_candidate = apply_replacement_atomically(
            ntk, subcircuit, output_bindings, SmallSynthResult{mockturtle::klut_network{}, {}, 0});
        if (!maybe_candidate.has_value()) {
          ++sat_unsuccessful;
          continue;
        }
        auto candidate_ntk = std::move(*maybe_candidate);
        phase = "trivial_equiv";
        if (!equivalent_sat(ntk, candidate_ntk)) {
          ++sat_unsuccessful;
          if (opts.verbose) {
            std::cout << "  rejected: trivial replacement is not equivalent\n";
          }
          continue;
        }
        phase = "trivial_reference_equiv";
        if (!reference_equivalence_holds(candidate_ntk)) {
          ++sat_unsuccessful;
          if (opts.verbose) {
            std::cout << "  rejected: trivial replacement breaks equivalence to input\n";
          }
          continue;
        }
        ntk = remove_not_gates(mockturtle::cleanup_dangling(candidate_ntk));
        ++successful_replacements;
        if (!first_improvement_recorded) {
          first_improvement_recorded = true;
          first_improvement_kind = "trivial";
        }
        improved = true;
        continue;
      }

      if (opts.verbose) {
        std::cout << "Pass " << pass + 1
                  << ": cut_inputs=" << subcircuit.inputs.size()
                  << " subckt_nodes=" << subcircuit.gates.size()
                  << " subckt_cost=" << subcircuit.cost
                  << " outputs=" << subcircuit.outputs.size()
                  << " filtered_outputs=" << filtered_outputs.size()
                  << " -> SAT budget " << opts.time_limit_sec << " sec\n";
      }

      ++total_sat_attempts;
      phase = "small_synth";
      auto replacement =
          small_synth_kissat(filtered_tt, subcircuit.cost - 1, opts.time_limit_sec * 1000);
      if (!replacement) {
        ++sat_unsuccessful;
        continue;
      }

      phase = "atomic_insert";
      auto maybe_candidate = apply_replacement_atomically(ntk, subcircuit, output_bindings,
                                                          *replacement);
      if (!maybe_candidate.has_value()) {
        ++sat_unsuccessful;
        continue;
      }
      auto candidate_ntk = std::move(*maybe_candidate);
      phase = "equiv";
      if (!equivalent_sat(ntk, candidate_ntk)) {
        ++sat_unsuccessful;
        if (opts.verbose) {
          std::cout << "  rejected: candidate replacement is not equivalent\n";
        }
        continue;
      }
      phase = "reference_equiv";
      if (!reference_equivalence_holds(candidate_ntk)) {
        ++sat_unsuccessful;
        if (opts.verbose) {
          std::cout << "  rejected: candidate replacement breaks equivalence to input\n";
        }
        continue;
      }

      ntk = remove_not_gates(mockturtle::cleanup_dangling(candidate_ntk));
      ++successful_replacements;
      if (!first_improvement_recorded) {
        first_improvement_recorded = true;
        first_improvement_kind = "per_window_sat";
        first_improvement_sat_stats = replacement->sat_stats;
      }
      improved = true;
      break;
      } catch (std::out_of_range const& ex) {
        std::cerr << "debug: out_of_range in phase=" << phase
                  << " cut_inputs=" << subcircuit.inputs.size()
                  << " subckt_nodes=" << subcircuit.gates.size()
                  << " subckt_cost=" << subcircuit.cost
                  << " outputs=" << subcircuit.outputs.size()
                  << " error=" << ex.what() << "\n";
        throw;
      }
    }

    if (stopped_by_global_limit) {
      break;
    }

    if (opts.verbose) {
      std::cout << "Pass " << pass + 1 << " summary: good_cuts=" << good_cuts.size()
                << " candidate_subcircuits=" << subcircuits.size()
                << " improved=" << (improved ? 1 : 0) << "\n";
    }

    if (!improved) {
      break;
    }
  }

  std::cout << "Optimization summary:\n";
  std::cout << "  Nodes with cuts: " << total_nodes_with_cuts << "\n";
  std::cout << "  Enumerated cuts: " << total_cuts << "\n";
  std::cout << "  Aggregated cuts: " << total_aggregated_cuts << "\n";
  std::cout << "  Candidate subcircuits: " << total_candidate_subcircuits << "\n";
  std::cout << "  Skipped tiny cuts: " << skipped_small_cuts << "\n";
  std::cout << "  Skipped tiny subcircuits: " << skipped_small_subcircuits << "\n";
  std::cout << "  Skipped oversized subcircuits: " << skipped_large_subcircuits << "\n";
  std::cout << "  Skipped trivial-output cases: " << skipped_trivial_outputs << "\n";
  std::cout << "  Skipped by window filter: " << skipped_window_filter << "\n";
  std::cout << "  Skipped by ranking limit: " << skipped_by_ranking_limit << "\n";
  std::cout << "  SAT attempts: " << total_sat_attempts << "\n";
  std::cout << "  SAT without improvement: " << sat_unsuccessful << "\n";
  std::cout << "  Successful replacements: " << successful_replacements << "\n";
  std::cout << "  First improvement kind: " << first_improvement_kind << "\n";
  if (first_improvement_kind == "per_window_sat" || first_improvement_kind == "whole_network_sat") {
    std::cout << "  First improvement SAT vars: " << first_improvement_sat_stats.variables << "\n";
    std::cout << "  First improvement SAT clauses: " << first_improvement_sat_stats.clauses << "\n";
    std::cout << "  First improvement SAT care rows: " << first_improvement_sat_stats.relevant_assignments << "\n";
  }
  if (stopped_by_global_limit) {
    std::cout << "  Stopped by global time limit: yes (" << opts.global_time_limit_sec
              << " sec)\n";
  }
  return ntk;
}

}  // namespace thesis
