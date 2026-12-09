// Neutral stubs for PC-only symbols listed in hen/mod_compat_symbols.txt.
// Weak, so a real definition linked in wins; nops give funchook 12 bytes to patch.
#if defined(__SWITCH__)
extern "C" __attribute__((used, noinline, weak, visibility("default"))) void aleks2_pc_only_0()
    __asm__("_ZN8borealis7discord15update_presenceENS0_8PresenceE");
extern "C" void aleks2_pc_only_0() {
    __asm__ volatile("nop\n\tnop\n\tnop");
}
#endif
