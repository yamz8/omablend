#pragma once

// Qt keeps the shaders it has made in one file for each app, and a process that
// draws waits its turn for it, asking less and less often the longer it waits.
// With several renders at once, as when agents work side by side, some waited until
// they gave up. So one process at a time uses the file, and any other makes its
// own shaders, which takes a fraction of a second.

// Call before anything is drawn. Whether this process has the file, until it ends.
bool claimShaderCache();
