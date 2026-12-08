// Where every thread is (port of larp-loader stacks.rs):
// `LARP_STACKS=<seconds>[,<seconds>...]` prints each thread's unwound stack
// as `module+rva` that many seconds after dump_stacks_on_schedule, to find
// what a title waits on.
#pragma once

namespace larp::stacks {

// Prints every other thread's stack to stderr. Each thread is suspended
// only while its context is read and unwound into a buffer allocated
// beforehand (it may hold the heap lock).
void dump_stacks();

// Reads LARP_STACKS and, if set, starts a thread that prints every thread's
// stack at each listed time (seconds from now).
void dump_stacks_on_schedule();

}  // namespace larp::stacks
