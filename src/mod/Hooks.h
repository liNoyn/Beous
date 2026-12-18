// Every place where Beous hooks BDS.

#pragma once

namespace beous {

// The hooks stay for the life of the process (see BeousMod::disable): call it once.
void installHooks();

} // namespace beous
