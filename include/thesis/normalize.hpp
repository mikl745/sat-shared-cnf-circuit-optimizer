#pragma once

#include <mockturtle/networks/klut.hpp>

namespace thesis {

// Rebuilds the network so that all internal unary nodes are absorbed into
// complemented edges or constants.
//
// Guarantees:
// 1. Preserves circuit functionality.
// 2. Does not introduce internal 1-input LUT nodes.
// 3. Keeps only constants, PIs, complemented edges, and multi-input LUT nodes.
// 4. May leave complemented POs, which can later be materialized on export if needed.
mockturtle::klut_network remove_not_gates(mockturtle::klut_network const& ntk);

// Backward-compatible alias for the same standalone normalization pass.
mockturtle::klut_network normalize_network(mockturtle::klut_network const& ntk);

}  // namespace thesis
