#include "thesis/equiv.hpp"

#include "thesis/sat_kissat.hpp"

#include <kitty/bit_operations.hpp>
#include <kitty/dynamic_truth_table.hpp>
#include <mockturtle/views/topo_view.hpp>

#include <unordered_map>
#include <vector>

namespace thesis {
namespace {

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
    bool output = kitty::get_bit(func, mask);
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

struct NetworkVars {
  std::unordered_map<mockturtle::klut_network::node, int> node_var;
  std::vector<int> po_vars;
};

}  // namespace

std::vector<kitty::dynamic_truth_table> compute_output_truth_tables(
    mockturtle::klut_network const& ntk) {
  mockturtle::topo_view topo{ntk};
  int const num_vars = static_cast<int>(topo.num_pis());
  std::unordered_map<mockturtle::klut_network::node, kitty::dynamic_truth_table> truth_tables;
  truth_tables.reserve(topo.size());

  auto const0_node = topo.get_node(topo.get_constant(false));
  auto const1_node = topo.get_node(topo.get_constant(true));
  truth_tables.emplace(const0_node, kitty::dynamic_truth_table(num_vars));

  kitty::dynamic_truth_table const1_tt(num_vars);
  for (uint64_t i = 0; i < (num_vars == 0 ? 1ull : (1ull << num_vars)); ++i) {
    kitty::set_bit(const1_tt, static_cast<uint32_t>(i));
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
    topo.foreach_fanin(node, [&](auto const& signal) {
      auto tt = truth_tables.at(topo.get_node(signal));
      if (topo.is_complemented(signal)) {
        tt = ~tt;
      }
      fanin_tts.push_back(std::move(tt));
    });

    auto composed = kitty::compose_truth_table(topo.node_function(node), fanin_tts);
    truth_tables.emplace(node, std::move(composed));
  });

  std::vector<kitty::dynamic_truth_table> outputs;
  outputs.reserve(topo.num_pos());
  topo.foreach_po([&](auto const& po) {
    auto tt = truth_tables.at(topo.get_node(po));
    if (topo.is_complemented(po)) {
      tt = ~tt;
    }
    outputs.push_back(std::move(tt));
  });
  return outputs;
}

namespace {

NetworkVars encode_network(CnfBuilder& builder, mockturtle::klut_network const& ntk,
                           std::vector<int> const& shared_pi_vars) {
  mockturtle::topo_view topo{ntk};
  NetworkVars vars;

  auto const0_node = topo.get_node(topo.get_constant(false));
  auto const1_node = topo.get_node(topo.get_constant(true));
  vars.node_var[const0_node] = builder.new_var();
  builder.add_unit(-vars.node_var.at(const0_node));
  if (const1_node != const0_node) {
    vars.node_var[const1_node] = builder.new_var();
    builder.add_unit(vars.node_var.at(const1_node));
  }

  int pi_index = 0;
  topo.foreach_pi([&](auto const& pi) { vars.node_var[topo.get_node(pi)] = shared_pi_vars.at(pi_index++); });

  topo.foreach_node([&](auto node) {
    if (topo.is_constant(node) || topo.is_pi(node)) {
      return;
    }

    int var = builder.new_var();
    vars.node_var[node] = var;

    std::vector<int> child_vars;
    std::vector<bool> child_compl;
    child_vars.reserve(topo.fanin_size(node));
    child_compl.reserve(topo.fanin_size(node));
    topo.foreach_fanin(node, [&](auto const& signal) {
      child_vars.push_back(vars.node_var.at(topo.get_node(signal)));
      child_compl.push_back(topo.is_complemented(signal));
    });

    encode_lut_node(builder, var, child_vars, child_compl, topo.node_function(node));
  });

  topo.foreach_po([&](auto const& po) {
    int var = builder.new_var();
    vars.po_vars.push_back(var);
    int source = vars.node_var.at(topo.get_node(po));
    int signal_lit = topo.is_complemented(po) ? -source : source;
    builder.add_clause({-var, signal_lit});
    builder.add_clause({var, -signal_lit});
  });

  return vars;
}

void encode_xor(CnfBuilder& builder, int x, int a, int b) {
  builder.add_clause({-a, -b, -x});
  builder.add_clause({a, b, -x});
  builder.add_clause({-a, b, x});
  builder.add_clause({a, -b, x});
}

}  // namespace

bool equivalent_sat(mockturtle::klut_network const& lhs, mockturtle::klut_network const& rhs) {
  if (lhs.num_pis() != rhs.num_pis() || lhs.num_pos() != rhs.num_pos()) {
    return false;
  }

  if (lhs.num_pis() <= 12) {
    auto lhs_tts = compute_output_truth_tables(lhs);
    auto rhs_tts = compute_output_truth_tables(rhs);
    return lhs_tts == rhs_tts;
  }

  CnfBuilder builder;
  std::vector<int> pi_vars;
  pi_vars.reserve(lhs.num_pis());
  for (uint32_t i = 0; i < lhs.num_pis(); ++i) {
    pi_vars.push_back(builder.new_var());
  }

  auto lhs_vars = encode_network(builder, lhs, pi_vars);
  auto rhs_vars = encode_network(builder, rhs, pi_vars);

  std::vector<int> diffs;
  diffs.reserve(lhs_vars.po_vars.size());
  for (size_t i = 0; i < lhs_vars.po_vars.size(); ++i) {
    int diff = builder.new_var();
    encode_xor(builder, diff, lhs_vars.po_vars[i], rhs_vars.po_vars[i]);
    diffs.push_back(diff);
  }
  builder.add_clause(diffs);

  return !solve_cnf_kissat(builder.cnf).satisfiable;
}

}  // namespace thesis
