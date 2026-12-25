// QuickJS-ng 0.19.0: `quickjs-amalgam.zip` of its release, with this SHA-256:
// 755a7a2f1c432402e31d7b7e903be09ce30d73a3be6ed4c9f219e1c0621946c7
// Only the condition of `DIRECT_DISPATCH` is changed: Clang has computed jumps on Windows too, and
// scripts take 11% less time with them.
// Only the second process of `host_win.c` runs it.
#pragma clang diagnostic ignored "-Weverything"
#include "quickjs/quickjs-amalgam.c"
