#pragma once
#include <cstdint>

// How a vessel's interior meets local gravity. Chosen when a world is created and saved with it.
// See docs/simulation.md.
enum class carry_model : uint8_t { deferred_reaction,
                                   resting_reaction,
                                   interior_copies,
                                   count };
