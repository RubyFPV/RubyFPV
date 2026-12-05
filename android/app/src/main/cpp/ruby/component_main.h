#pragma once

// Force-included into the main source of every Ruby component, which is
// compiled with -Dmain=ruby_component_main: this declaration gives the renamed
// main() C linkage, so the component registry finds it with dlsym().

#ifdef __cplusplus
extern "C"
#endif
int ruby_component_main(int argc, char* argv[]);
