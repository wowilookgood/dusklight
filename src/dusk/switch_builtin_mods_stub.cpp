// Switch 2: no mod is compiled into the NRO. These empty tables satisfy switch_builtin_mods.hpp; every mod loads
// from the card through the ELF loader (switch_native_loader.cpp).
#include "dusk/switch_builtin_mods.hpp"

namespace dusk::mods::loader::detail {
const BuiltinMod kBuiltinMods[] = {{nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}};
const BuiltinSymbol kBuiltinSymbols[] = {{nullptr, nullptr, false}};
}  // namespace dusk::mods::loader::detail
