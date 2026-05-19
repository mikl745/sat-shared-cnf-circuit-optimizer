#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

extern "C" {
#include "kissat.h"
}

namespace {

struct CliOptions {
  std::vector<std::string> patterns;
  int exact_cost = 0;
  int time_limit_sec = 60;
};

std::string usage() {
  return "thesis_tt_synth_legacy --tt <pattern> [--tt <pattern> ...] --exact_cost N "
         "[--time_limit_sec T]";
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

bool is_power_of_two(size_t n) { return n > 0 && (n & (n - 1)) == 0; }

bool parse_args(int argc, char** argv, CliOptions& opts, std::string& error) {
  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (is_flag(arg, "--help") || is_flag(arg, "-h")) {
      error = usage();
      return false;
    }
    if (is_flag(arg, "--tt")) {
      if (i + 1 >= argc) {
        error = "Missing value for --tt";
        return false;
      }
      opts.patterns.emplace_back(argv[++i]);
      continue;
    }
    if (is_flag(arg, "--exact_cost")) {
      if (!parse_int(argv, argc, i, "--exact_cost", opts.exact_cost, error)) return false;
      continue;
    }
    if (is_flag(arg, "--time_limit_sec")) {
      if (!parse_int(argv, argc, i, "--time_limit_sec", opts.time_limit_sec, error)) return false;
      continue;
    }
    error = "Unknown arg: " + std::string(arg) + "\n\n" + usage();
    return false;
  }

  if (opts.patterns.empty()) {
    error = "At least one --tt is required.\n\n" + usage();
    return false;
  }
  if (opts.exact_cost <= 0 || opts.time_limit_sec <= 0) {
    error = "--exact_cost and --time_limit_sec must be positive.\n\n" + usage();
    return false;
  }
  size_t const pattern_size = opts.patterns.front().size();
  if (!is_power_of_two(pattern_size)) {
    error = "Truth-table length must be a power of two.";
    return false;
  }
  for (auto const& pattern : opts.patterns) {
    if (pattern.size() != pattern_size) {
      error = "All truth tables must have the same length.";
      return false;
    }
    for (char ch : pattern) {
      if (ch != '0' && ch != '1' && ch != '?') {
        error = "Truth tables may only contain 0, 1, or ?.";
        return false;
      }
    }
  }
  return true;
}

struct KissatTimeout {
  std::chrono::steady_clock::time_point start;
  long long limit_ms = 0;
};

static int kissat_terminate_cb(void* ptr) {
  auto* t = static_cast<KissatTimeout*>(ptr);
  auto now = std::chrono::steady_clock::now();
  long long elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(now - t->start).count();
  return elapsed >= t->limit_ms;
}

struct Gate2LUT {
  int in1;
  int in2;
  uint8_t tt4;
};

struct Circuit {
  int nInputs = 0;
  int nOutputs = 0;
  std::vector<Gate2LUT> gates;
  std::vector<int> outNode;
};

struct VarPool {
  int nextVar = 1;
  int newVar() { return nextVar++; }
};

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

  int solve() { return kissat_solve(solver); }
  int value(int var) const { return kissat_value(solver, var); }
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

struct ExactResult {
  Circuit circuit;
  int variables = 0;
  int clauses = 0;
  int relevant_assignments = 0;
  int cnf_build_ms = 0;
  int sat_solve_ms = 0;
};

std::optional<ExactResult> synthesize_fixed_gates_multiout(
    std::vector<std::string> const& outs, int nInputs, int nGates, long long per_attempt_ms) {
  if (nInputs <= 0 || nGates <= 0 || outs.empty()) return std::nullopt;

  int const nOutputs = static_cast<int>(outs.size());
  int const full_size = 1 << nInputs;
  for (auto const& out : outs) {
    if (static_cast<int>(out.size()) != full_size) return std::nullopt;
  }

  std::vector<int> relevant_t;
  relevant_t.reserve(full_size);
  for (int t = 0; t < full_size; ++t) {
    bool any = false;
    for (int o = 0; o < nOutputs; ++o) {
      if (outs[o][t] != '?') {
        any = true;
        break;
      }
    }
    if (any) relevant_t.push_back(t);
  }
  if (relevant_t.empty()) return std::nullopt;

  KissatSolver solver;
  VarPool pool;
  KissatTimeout timeout{std::chrono::steady_clock::now(), per_attempt_ms};
  kissat_set_terminate(solver.solver, &timeout, kissat_terminate_cb);
  auto const build_start = std::chrono::steady_clock::now();

  std::unordered_map<long long, int> val_var;
  val_var.reserve(static_cast<size_t>(nInputs + nGates) * std::max<size_t>(1, relevant_t.size()));
  auto key = [](int node_id, int t) -> long long {
    return (static_cast<long long>(node_id) << 32) ^ static_cast<unsigned int>(t);
  };
  auto get_val_var = [&](int node_id, int t) -> int {
    long long const k = key(node_id, t);
    auto it = val_var.find(k);
    if (it != val_var.end()) return it->second;
    int const v = pool.newVar();
    val_var.emplace(k, v);
    return v;
  };

  for (int i = 0; i < nInputs; ++i) {
    for (int t : relevant_t) {
      bool bit = ((t >> (nInputs - 1 - i)) & 1) != 0;
      solver.add_clause({lit_for(get_val_var(i, t), bit)});
    }
  }

  std::vector<std::array<int, 4>> type_var(nGates);
  for (int g = 0; g < nGates; ++g) {
    for (int i = 0; i < 4; ++i) type_var[g][i] = pool.newVar();
  }

  std::vector<std::vector<std::tuple<int, int, int>>> pred_vars(nGates);
  for (int g = 0; g < nGates; ++g) {
    int const max_pred_node = nInputs + g;
    std::vector<int> onehot;
    for (int p = 0; p < max_pred_node; ++p) {
      for (int q = p + 1; q < max_pred_node; ++q) {
        int pv = pool.newVar();
        pred_vars[g].push_back({p, q, pv});
        onehot.push_back(pv);
      }
    }
    add_exactly_one(solver, onehot);
  }

  int const total_nodes = nInputs + nGates;
  std::vector<std::vector<int>> out_sel(nOutputs, std::vector<int>(total_nodes));
  for (int o = 0; o < nOutputs; ++o) {
    std::vector<int> onehot;
    for (int node = 0; node < total_nodes; ++node) {
      out_sel[o][node] = pool.newVar();
      onehot.push_back(out_sel[o][node]);
    }
    add_exactly_one(solver, onehot);
  }

  for (int g = 0; g < nGates; ++g) {
    int const g_node = nInputs + g;
    for (auto const& [p, q, pv] : pred_vars[g]) {
      for (int t : relevant_t) {
        int const v_g = get_val_var(g_node, t);
        int const v_p = get_val_var(p, t);
        int const v_q = get_val_var(q, t);
        for (int b = 0; b <= 1; ++b) {
          for (int c = 0; c <= 1; ++c) {
            int const idx = 2 * b + c;
            int const f = type_var[g][idx];
            int const lit_bp = b ? v_p : -v_p;
            int const lit_bq = c ? v_q : -v_q;
            solver.add_clause({-pv, -lit_bp, -lit_bq, -f, v_g});
            solver.add_clause({-pv, -lit_bp, -lit_bq, f, -v_g});
          }
        }
      }
    }
  }

  for (int t : relevant_t) {
    for (int o = 0; o < nOutputs; ++o) {
      char want = outs[o][t];
      if (want == '?') continue;
      bool out_bit = want == '1';
      for (int node = 0; node < total_nodes; ++node) {
        solver.add_clause({-out_sel[o][node], lit_for(get_val_var(node, t), out_bit)});
      }
    }
  }

  auto const build_end = std::chrono::steady_clock::now();
  int const res = solver.solve();
  auto const solve_end = std::chrono::steady_clock::now();
  if (res != 10) return std::nullopt;

  ExactResult result;
  auto& circuit = result.circuit;
  circuit.nInputs = nInputs;
  circuit.nOutputs = nOutputs;
  circuit.gates.resize(nGates);
  circuit.outNode.resize(nOutputs, -1);

  for (int g = 0; g < nGates; ++g) {
    int chosen_p = -1;
    int chosen_q = -1;
    for (auto const& [p, q, pv] : pred_vars[g]) {
      if (solver.value(pv) > 0) {
        chosen_p = p;
        chosen_q = q;
        break;
      }
    }
    if (chosen_p < 0) return std::nullopt;

    uint8_t tt4 = 0;
    for (int i = 0; i < 4; ++i) {
      if (solver.value(type_var[g][i]) > 0) tt4 |= static_cast<uint8_t>(1u << i);
    }
    circuit.gates[g] = Gate2LUT{chosen_p, chosen_q, tt4};
  }

  for (int o = 0; o < nOutputs; ++o) {
    for (int node = 0; node < total_nodes; ++node) {
      if (solver.value(out_sel[o][node]) > 0) {
        circuit.outNode[o] = node;
        break;
      }
    }
    if (circuit.outNode[o] < 0) return std::nullopt;
  }

  result.variables = pool.nextVar - 1;
  result.clauses = solver.clause_count;
  result.relevant_assignments = static_cast<int>(relevant_t.size());
  result.cnf_build_ms = static_cast<int>(
      std::chrono::duration_cast<std::chrono::milliseconds>(build_end - build_start).count());
  result.sat_solve_ms = static_cast<int>(
      std::chrono::duration_cast<std::chrono::milliseconds>(solve_end - build_end).count());
  return result;
}

bool eval_node(Circuit const& circuit, std::vector<bool> const& values, int node) {
  if (node < circuit.nInputs) return values.at(node);
  auto const& gate = circuit.gates.at(node - circuit.nInputs);
  bool const a = eval_node(circuit, values, gate.in1);
  bool const b = eval_node(circuit, values, gate.in2);
  int const idx = 2 * static_cast<int>(a) + static_cast<int>(b);
  return ((gate.tt4 >> idx) & 1u) != 0u;
}

bool verify(Circuit const& circuit, std::vector<std::string> const& patterns) {
  for (int t = 0; t < (1 << circuit.nInputs); ++t) {
    std::vector<bool> values(circuit.nInputs, false);
    for (int i = 0; i < circuit.nInputs; ++i) {
      values[i] = ((t >> (circuit.nInputs - 1 - i)) & 1) != 0;
    }
    for (int o = 0; o < circuit.nOutputs; ++o) {
      char want = patterns[o][t];
      if (want == '?') continue;
      bool got = eval_node(circuit, values, circuit.outNode[o]);
      if ((want == '1') != got) return false;
    }
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  CliOptions opts;
  std::string error;
  if (!parse_args(argc, argv, opts, error)) {
    std::cerr << error << "\n";
    return 1;
  }

  int n_inputs = 0;
  while ((1 << n_inputs) < static_cast<int>(opts.patterns.front().size())) ++n_inputs;

  auto const start = std::chrono::steady_clock::now();
  auto result = synthesize_fixed_gates_multiout(opts.patterns, n_inputs, opts.exact_cost,
                                                opts.time_limit_sec * 1000LL);
  auto const elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - start)
                              .count();

  std::cout << "result=" << (result ? "SAT" : "UNSAT_OR_TIMEOUT") << "\n";
  std::cout << "elapsed_ms=" << elapsed_ms << "\n";
  std::cout << "exact_cost=" << opts.exact_cost << "\n";
  std::cout << "outputs=" << opts.patterns.size() << "\n";
  std::cout << "allow_output_negation=0\n";
  std::cout << "legacy_tt4_order=1\n";

  if (!result) return 0;

  bool const ok = verify(result->circuit, opts.patterns);
  std::cout << "verified=" << (ok ? 1 : 0) << "\n";
  std::cout << "cost=" << static_cast<int>(result->circuit.gates.size()) << "\n";
  std::cout << "sat_vars=" << result->variables << "\n";
  std::cout << "sat_clauses=" << result->clauses << "\n";
  std::cout << "relevant_assignments=" << result->relevant_assignments << "\n";
  std::cout << "cnf_build_ms=" << result->cnf_build_ms << "\n";
  std::cout << "sat_solve_ms=" << result->sat_solve_ms << "\n";
  return ok ? 0 : 2;
}
