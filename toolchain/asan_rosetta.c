/* Linked into the ASan build (toolchain/b.sh asan). Under Rosetta, Mesa's JIT memory lies above the addresses ASan's
   shadow covers, so ASan's own memcpy and strlen crashed on it in every test with a window. This leaves them unchecked there by
   default; asan-test turns the check on again (ASAN_OPTIONS) for the tests without a GPU. */
const char *__asan_default_options(void) { return "replace_intrin=0:replace_str=0:intercept_strlen=0"; }
