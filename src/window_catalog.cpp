#include "thesis/window_catalog.hpp"

#include "thesis/cut_enum.hpp"
#include "thesis/normalize.hpp"
#include "thesis/sat_kissat.hpp"

#include <kitty/constructors.hpp>
#include <kitty/operations.hpp>
#include <mockturtle/algorithms/cleanup.hpp>
#include <mockturtle/views/topo_view.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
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

struct TruthTableWithDontCare {
  kitty::dynamic_truth_table value;
  std::optional<kitty::dynamic_truth_table> care_mask;
};

using Fanouts =
    std::unordered_map<mockturtle::klut_network::node, std::vector<mockturtle::klut_network::node>>;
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

using CutNodeHashMap = std::unordered_map<CutKey, std::unordered_set<uint32_t>, VectorHash>;

struct CnfBuilder {
  int next_var = 1;
  std::vector<std::vector<int>> cnf;

  int new_var() { return next_var++; }
  void add_clause(std::vector<int> clause) { cnf.push_back(std::move(clause)); }
  void add_unit(int lit) { cnf.push_back({lit}); }
};

struct EncodedNetwork {
  std::vector<std::vector<int>> cnf;
  std::unordered_map<mockturtle::klut_network::node, int> node_var;
};

using NodeTruthTables =
    std::unordered_map<mockturtle::klut_network::node, kitty::dynamic_truth_table>;

int lit_from_signal(int var, bool is_complemented, bool desired_value) {
  int signal_true_lit = is_complemented ? -var : var;
  return desired_value ? signal_true_lit : -signal_true_lit;
}

void encode_lut_node(CnfBuilder& builder, int out_var, std::vector<int> const& child_vars,
                     std::vector<bool> const& child_compl,
                     kitty::dynamic_truth_table const& func) {
  int k = static_cast<int>(child_vars.size());
  uint32_t rows = 1u << k;
  for (uint32_t assignment = 0; assignment < rows; ++assignment) {
    bool out_value = kitty::get_bit(func, assignment);
    std::unordered_map<int, bool> required_values;
    bool consistent = true;
    for (int i = 0; i < k; ++i) {
      bool desired_signal_value = ((assignment >> i) & 1u) != 0u;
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
    clause.reserve(required_values.size() + 1u);
    for (auto const& [var, desired_base_value] : required_values) {
      clause.push_back(desired_base_value ? -var : var);
    }
    clause.push_back(out_value ? out_var : -out_var);
    builder.add_clause(clause);
  }
}

NodeTruthTables compute_network_truth_tables(mockturtle::klut_network const& ntk) {
  mockturtle::topo_view topo{ntk};
  int num_vars = static_cast<int>(ntk.num_pis());
  NodeTruthTables truth_tables;
  truth_tables.reserve(topo.size());

  auto const0_node = topo.get_node(topo.get_constant(false));
  auto const1_node = topo.get_node(topo.get_constant(true));
  truth_tables.emplace(const0_node, kitty::dynamic_truth_table(num_vars));
  kitty::dynamic_truth_table const1_tt(num_vars);
  if (num_vars > 0) {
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

  std::vector<kitty::dynamic_truth_table> fanin_tts;
  topo.foreach_node([&](auto node) {
    if (topo.is_constant(node) || topo.is_pi(node)) {
      return;
    }
    fanin_tts.clear();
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

  return truth_tables;
}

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

CutNodeHashMap aggregate_cuts(mockturtle::klut_network const& ntk, CutsByNode const& cuts_by_node) {
  CutNodeHashMap cut_nodes;
  for (auto const& [node, cuts] : cuts_by_node) {
    for (auto const& cut : cuts) {
      cut_nodes[make_cut_key(ntk, cut)].insert(ntk.node_to_index(node));
    }
  }
  return cut_nodes;
}

std::vector<CutKey> collect_good_cuts(CutNodeHashMap& cut_nodes) {
  std::vector<CutKey> cuts;
  cuts.reserve(cut_nodes.size());
  for (auto const& [cut, _] : cut_nodes) {
    cuts.push_back(cut);
  }

  std::sort(cuts.begin(), cuts.end(), [](CutKey const& a, CutKey const& b) {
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
  filtered.reserve(good_cuts.size());
  for (auto const& cut : good_cuts) {
    if (cut.size() > 1) {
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

  topo.foreach_pi([&](auto const& pi) { encoded.node_var[topo.get_node(pi)] = builder.new_var(); });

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

void collect_signal_tts(
    mockturtle::klut_network const& ntk,
    std::unordered_map<mockturtle::klut_network::node, kitty::dynamic_truth_table>& truth_tables,
    mockturtle::klut_network::node node, std::vector<kitty::dynamic_truth_table>& fanin_tts) {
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
    std::vector<Subcircuit::BoundarySignal> const& inputs) {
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

std::vector<TruthTableWithDontCare> compute_output_truth_tables(mockturtle::klut_network const& ntk,
                                                                Subcircuit const& sc) {
  auto truth_tables = initialize_input_tts(sc.inputs);
  std::vector<kitty::dynamic_truth_table> fanin_tts;

  for (auto node : sc.gates) {
    collect_signal_tts(ntk, truth_tables, node, fanin_tts);
    auto composed = kitty::compose_truth_table(ntk.node_function(node), fanin_tts);
    truth_tables.emplace(node, std::move(composed));
  }

  std::vector<TruthTableWithDontCare> result;
  result.reserve(sc.outputs.size());
  for (auto const& output : sc.outputs) {
    auto tt = truth_tables.at(output.node);
    if (output.inverted) {
      tt = ~tt;
    }
    result.push_back({std::move(tt), std::nullopt});
  }
  return result;
}

bool apply_exact_dont_cares(mockturtle::klut_network const& ntk, Subcircuit const& sc,
                            std::vector<TruthTableWithDontCare>& outputs_tt,
                            EncodedNetwork const& encoded_network) {
  if (sc.inputs.empty() || outputs_tt.empty()) {
    return true;
  }

  int const num_local_inputs = static_cast<int>(sc.inputs.size());
  kitty::dynamic_truth_table care_mask(num_local_inputs);
  uint64_t const assignment_count = 1ull << num_local_inputs;

  for (uint64_t assignment = 0; assignment < assignment_count; ++assignment) {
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
    auto const sat = solve_cnf_kissat(cnf, 0);
    if (sat.satisfiable) {
      kitty::set_bit(care_mask, static_cast<uint32_t>(assignment));
    }
  }

  for (auto& output_tt : outputs_tt) {
    output_tt.care_mask = care_mask;
  }
  return true;
}

void apply_simulated_dont_cares(Subcircuit const& sc, NodeTruthTables const& network_tts,
                                std::vector<TruthTableWithDontCare>& outputs_tt) {
  if (sc.inputs.empty() || outputs_tt.empty()) {
    return;
  }

  int const num_local_inputs = static_cast<int>(sc.inputs.size());
  uint32_t const num_global_assignments = network_tts.begin()->second.num_bits();
  kitty::dynamic_truth_table care_mask(num_local_inputs);

  for (uint32_t assignment = 0; assignment < num_global_assignments; ++assignment) {
    uint32_t entry = 0;
    for (int i = 0; i < num_local_inputs; ++i) {
      auto const& input = sc.inputs[i];
      bool bit = kitty::get_bit(network_tts.at(input.node), assignment);
      if (input.inverted) {
        bit = !bit;
      }
      entry |= static_cast<uint32_t>(bit) << i;
    }
    kitty::set_bit(care_mask, entry);
  }

  for (auto& output_tt : outputs_tt) {
    output_tt.care_mask = care_mask;
  }
}

std::string tt_with_dont_cares_to_pattern(TruthTableWithDontCare const& tt) {
  std::string pattern;
  pattern.reserve(tt.value.num_bits());
  for (uint32_t bit = 0; bit < tt.value.num_bits(); ++bit) {
    bool const care = !tt.care_mask.has_value() || kitty::get_bit(*tt.care_mask, bit);
    if (!care) {
      pattern.push_back('?');
    } else {
      pattern.push_back(kitty::get_bit(tt.value, bit) ? '1' : '0');
    }
  }
  return pattern;
}

WindowRecord convert_subcircuit(mockturtle::klut_network const& ntk, Subcircuit const& subcircuit,
                                EncodedNetwork const* encoded_network,
                                NodeTruthTables const* network_tts) {
  WindowRecord record;
  record.inputs.reserve(subcircuit.inputs.size());
  for (auto const& input : subcircuit.inputs) {
    record.inputs.push_back({ntk.node_to_index(input.node), input.inverted});
  }
  record.gates.reserve(subcircuit.gates.size());
  for (auto gate : subcircuit.gates) {
    record.gates.push_back(ntk.node_to_index(gate));
  }
  record.outputs.reserve(subcircuit.outputs.size());
  for (auto const& output : subcircuit.outputs) {
    record.outputs.push_back({ntk.node_to_index(output.node), output.inverted});
  }
  record.cost = subcircuit.cost;
  auto output_tts = compute_output_truth_tables(ntk, subcircuit);
  if (network_tts != nullptr) {
    apply_simulated_dont_cares(subcircuit, *network_tts, output_tts);
  } else if (encoded_network != nullptr) {
    apply_exact_dont_cares(ntk, subcircuit, output_tts, *encoded_network);
  }
  record.output_patterns.reserve(output_tts.size());
  for (auto const& output_tt : output_tts) {
    record.output_patterns.push_back(tt_with_dont_cares_to_pattern(output_tt));
  }
  return record;
}

std::string boundary_signal_to_json(WindowBoundarySignal const& signal) {
  std::ostringstream os;
  os << "{\"node_index\":" << signal.node_index << ",\"inverted\":"
     << (signal.inverted ? "true" : "false") << "}";
  return os.str();
}

std::string escape_json(std::string const& text) {
  std::ostringstream os;
  for (char c : text) {
    switch (c) {
      case '\\':
        os << "\\\\";
        break;
      case '"':
        os << "\\\"";
        break;
      case '\n':
        os << "\\n";
        break;
      case '\r':
        os << "\\r";
        break;
      case '\t':
        os << "\\t";
        break;
      default:
        os << c;
        break;
    }
  }
  return os.str();
}

}  // namespace

mockturtle::klut_network prepare_window_catalog_network(mockturtle::klut_network const& input) {
  return remove_not_gates(mockturtle::cleanup_dangling(input));
}

std::vector<WindowGroup> build_window_catalog_prepared(mockturtle::klut_network const& ntk,
                                                       WindowCatalogOptions const& opts) {
  std::optional<NodeTruthTables> network_tts;
  std::optional<EncodedNetwork> encoded_network;
  if (ntk.num_pis() <= 16u) {
    network_tts = compute_network_truth_tables(ntk);
  } else {
    encoded_network = encode_network_for_sat(ntk);
  }

  auto fanouts = build_fanouts(ntk);
  auto cuts_by_node = enumerate_cuts(ntk, opts.cut_size, opts.cut_limit, opts.fanin_limit);
  auto cut_nodes = aggregate_cuts(ntk, cuts_by_node);
  auto good_cuts = collect_good_cuts(cut_nodes);
  auto subcircuits = build_subcircuits(ntk, fanouts, cut_nodes, good_cuts);

  std::map<std::pair<int, int>, std::vector<WindowRecord>> grouped;
  for (auto const& subcircuit : subcircuits) {
    int const num_inputs = static_cast<int>(subcircuit.inputs.size());
    int const num_outputs = static_cast<int>(subcircuit.outputs.size());

    if (opts.only_inputs.has_value() && num_inputs != *opts.only_inputs) {
      continue;
    }
    if (opts.only_outputs.has_value() && num_outputs != *opts.only_outputs) {
      continue;
    }
    if (opts.exact_cost.has_value() && subcircuit.cost != *opts.exact_cost) {
      continue;
    }
    if (opts.max_cost.has_value() && subcircuit.cost > *opts.max_cost) {
      continue;
    }

    grouped[{num_inputs, num_outputs}].push_back(convert_subcircuit(
        ntk, subcircuit, encoded_network ? &*encoded_network : nullptr,
        network_tts ? &*network_tts : nullptr));
  }

  std::vector<WindowGroup> groups;
  groups.reserve(grouped.size());
  for (auto& [key, windows] : grouped) {
    std::sort(windows.begin(), windows.end(), [](WindowRecord const& lhs, WindowRecord const& rhs) {
      if (lhs.cost != rhs.cost) {
        return lhs.cost > rhs.cost;
      }
      if (lhs.gates.size() != rhs.gates.size()) {
        return lhs.gates.size() > rhs.gates.size();
      }
      return lhs.inputs.size() < rhs.inputs.size();
    });
    groups.push_back(WindowGroup{key.first, key.second, std::move(windows)});
  }
  return groups;
}

std::vector<WindowGroup> build_window_catalog(mockturtle::klut_network const& input,
                                             WindowCatalogOptions const& opts) {
  return build_window_catalog_prepared(prepare_window_catalog_network(input), opts);
}

std::string window_catalog_to_json(std::vector<WindowGroup> const& groups) {
  std::ostringstream os;
  os << "{\n  \"groups\": [\n";
  for (size_t gi = 0; gi < groups.size(); ++gi) {
    auto const& group = groups[gi];
    os << "    {\n";
    os << "      \"num_inputs\": " << group.num_inputs << ",\n";
    os << "      \"num_outputs\": " << group.num_outputs << ",\n";
    os << "      \"count\": " << group.windows.size() << ",\n";
    os << "      \"windows\": [\n";
    for (size_t wi = 0; wi < group.windows.size(); ++wi) {
      auto const& window = group.windows[wi];
      os << "        {\n";
      os << "          \"cost\": " << window.cost << ",\n";

      os << "          \"inputs\": [";
      for (size_t i = 0; i < window.inputs.size(); ++i) {
        if (i != 0) os << ", ";
        os << boundary_signal_to_json(window.inputs[i]);
      }
      os << "],\n";

      os << "          \"gates\": [";
      for (size_t i = 0; i < window.gates.size(); ++i) {
        if (i != 0) os << ", ";
        os << window.gates[i];
      }
      os << "],\n";

      os << "          \"outputs\": [";
      for (size_t i = 0; i < window.outputs.size(); ++i) {
        if (i != 0) os << ", ";
        os << boundary_signal_to_json(window.outputs[i]);
      }
      os << "],\n";

      os << "          \"output_patterns\": [";
      for (size_t i = 0; i < window.output_patterns.size(); ++i) {
        if (i != 0) os << ", ";
        os << "\"" << escape_json(window.output_patterns[i]) << "\"";
      }
      os << "]\n";
      os << "        }";
      if (wi + 1 != group.windows.size()) {
        os << ",";
      }
      os << "\n";
    }
    os << "      ]\n";
    os << "    }";
    if (gi + 1 != groups.size()) {
      os << ",";
    }
    os << "\n";
  }
  os << "  ]\n}\n";
  return os.str();
}

}  // namespace thesis
