#ifndef JFSH_MODULES_ZSELECT_H
#define JFSH_MODULES_ZSELECT_H
// jfsh/modules/zselect.h — the `zsh/zselect` module (M11 Phase 11a).
//
// Contributes `zselect`, select(2) on file descriptors, as zsh's:
//
//   zselect [-rwe] [-t timeout] [-a array | -A assoc] fd …
//
// `-r`, `-w` and `-e` say which set the following fds go to (read by
// default); `-t` is in hundredths of a second.  The ready fds go to
// $reply (or the -a array) as `-r 0 -w 1`, or to the -A association as
// fd → "rw".  0 when one is ready, 1 on a timeout or an error.

#include <jfsh/modules/module.h>

namespace jfsh {

void register_zselect_module(ModuleManager& mm);

}  // namespace jfsh

#endif  // JFSH_MODULES_ZSELECT_H
