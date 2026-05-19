#pragma once

#include <kitty/constructors.hpp>
#include <kitty/dynamic_truth_table.hpp>
#include <lorina/bench.hpp>
#include <mockturtle/traits.hpp>

#include <cassert>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace thesis {

template <typename Ntk>
class bench_reader_ext : public lorina::bench_reader {
 public:
  explicit bench_reader_ext(Ntk& ntk) : ntk_(ntk) {
    static_assert(mockturtle::is_network_type_v<Ntk>, "Ntk is not a network type");
    static_assert(mockturtle::has_create_pi_v<Ntk>, "Ntk missing create_pi");
    static_assert(mockturtle::has_create_po_v<Ntk>, "Ntk missing create_po");
    static_assert(mockturtle::has_get_constant_v<Ntk>, "Ntk missing get_constant");
    static_assert(mockturtle::has_create_node_v<Ntk>, "Ntk missing create_node");
    signals_["gnd"] = ntk_.get_constant(false);
    signals_["vdd"] = ntk_.get_constant(true);
  }

  ~bench_reader_ext() {
    for (auto const& output : outputs_) {
      ntk_.create_po(signals_.at(output));
    }
  }

  void on_input(std::string const& name) const override {
    signals_[name] = ntk_.create_pi();
    if constexpr (mockturtle::has_set_name_v<Ntk>) {
      ntk_.set_name(signals_[name], name);
    }
  }

  void on_output(std::string const& name) const override {
    if constexpr (mockturtle::has_set_output_name_v<Ntk>) {
      ntk_.set_output_name(outputs_.size(), name);
    }
    outputs_.push_back(name);
  }

  void on_assign(std::string const& input, std::string const& output) const override {
    signals_[output] = lookup_signal(input);
  }

  void on_gate(std::vector<std::string> const& inputs, std::string const& output,
               std::string const& type) const override {
    if (type.size() > 2 && std::string_view(type).substr(0, 2) == "0x" && inputs.size() <= 6u) {
      kitty::dynamic_truth_table tt(static_cast<int>(inputs.size()));
      kitty::create_from_hex_string(tt, type.substr(2));
      std::vector<mockturtle::signal<Ntk>> input_signals;
      for (auto const& input : inputs) {
        input_signals.push_back(lookup_signal(input));
      }
      signals_[output] = ntk_.create_node(input_signals, tt);
      return;
    }

    std::vector<mockturtle::signal<Ntk>> input_signals;
    for (auto const& input : inputs) {
      input_signals.push_back(lookup_signal(input));
    }

    kitty::dynamic_truth_table tt(static_cast<int>(inputs.size()));
    std::vector<kitty::dynamic_truth_table> vars(inputs.size(), tt);
    for (auto i = 0u; i < inputs.size(); ++i) {
      kitty::create_nth_var(vars[i], i);
    }

    auto nary_reduce = [&](std::string_view op) {
      assert(!inputs.empty());
      tt = vars.at(0u);
      auto const base_op =
          (op == "NAND") ? std::string_view("AND")
          : (op == "NOR") ? std::string_view("OR")
          : (op == "NXOR" || op == "XNOR") ? std::string_view("XOR")
                                           : op;
      for (auto i = 1u; i < vars.size(); ++i) {
        if (base_op == "AND") tt &= vars.at(i);
        else if (base_op == "OR") tt |= vars.at(i);
        else if (base_op == "XOR") tt ^= vars.at(i);
        else assert(false && "unsupported n-ary op");
      }
      if (op == "NAND" || op == "NOR" || op == "NXOR" || op == "XNOR") {
        tt = ~tt;
      }
    };

    auto cmp_binop = [&](std::string_view op) {
      assert(inputs.size() == 2u);
      auto a = vars.at(0u);
      auto b = vars.at(1u);
      if (op == "GEQ") tt = a | ~b;
      else if (op == "LT") tt = ~(a | ~b);
      else if (op == "LEQ") tt = (~a) | b;
      else if (op == "GT") tt = ~((~a) | b);
      else assert(false && "unsupported compare op");
    };

    if (type == "NOT") {
      assert(inputs.size() == 1u);
      tt = ~vars.at(0u);
    } else if (type == "BUFF" || type == "BUF") {
      assert(inputs.size() == 1u);
      tt = vars.at(0u);
    } else if (type == "0") {
      assert(inputs.empty());
      signals_[output] = ntk_.get_constant(false);
      return;
    } else if (type == "1") {
      assert(inputs.empty());
      signals_[output] = ntk_.get_constant(true);
      return;
    } else if (type == "AND" || type == "NAND" || type == "OR" || type == "NOR" ||
               type == "XOR" || type == "NXOR" || type == "XNOR") {
      nary_reduce(type);
    } else {
      cmp_binop(type);
    }

    signals_[output] = ntk_.create_node(input_signals, tt);
  }

 private:
  mockturtle::signal<Ntk> lookup_signal(std::string const& name) const {
    auto it = signals_.find(name);
    if (it == signals_.end()) {
      throw std::runtime_error("Unknown BENCH signal: " + name +
                               ". Most likely the file uses an undeclared input or gate.");
    }
    return it->second;
  }

  Ntk& ntk_;
  mutable std::map<std::string, mockturtle::signal<Ntk>> signals_;
  mutable std::vector<std::string> outputs_;
};

}  // namespace thesis
