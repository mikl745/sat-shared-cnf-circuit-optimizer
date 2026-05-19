#pragma once

#include "thesis/smallsynth.hpp"
#include "thesis/window_catalog.hpp"

#include <mockturtle/networks/klut.hpp>

#include <optional>

namespace thesis {

std::optional<mockturtle::klut_network> apply_window_replacement(
    mockturtle::klut_network const& ntk, WindowRecord const& window,
    SmallSynthResult const& replacement);

}  // namespace thesis
