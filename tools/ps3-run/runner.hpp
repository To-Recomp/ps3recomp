// The runner of a translated PS3 game: command line, run-time set-up, module mapping with the plain files of the player, front end.
// A game executable is `int main(int argc, char** argv) { return ps3rt_run_main(argc, argv); }` linked with the code ps3-gen
// generated (it defines ps3gen_modules / ps3gen_module_count, see include/ps3rt/abi.hpp).
#pragma once

int ps3rt_run_main(int argc, char** argv);
