// Platforms without clipboard file support yet: a list from the peer is
// simply not offered, and local copies aren't announced.
#include "common/clipfiles.h"

namespace rd {

std::unique_ptr<ClipFiles> ClipFiles::create() { return nullptr; }
bool ClipFiles::textIsFileNames() { return false; }

}  // namespace rd
