#pragma once

// fbgraphics backend that presents the software-rendered Ruby UI on the
// Android overlay surface (see compat/ruby_android_bridge.h).

#include "fbgraphics.h"

#ifdef __cplusplus
extern "C" {
#endif

// Creates an RGBA context. The render height is fixed (720 lines, Ruby's UI is
// laid out for HD); the width follows the overlay surface's aspect ratio.
struct _fbg* fbg_androidSetup(void);

#ifdef __cplusplus
}
#endif
