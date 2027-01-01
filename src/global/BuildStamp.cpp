#include "include/global/BuildStamp.hpp"

// Alone in this file: no compiler cache can reuse a file that contains __TIME__.
const char BUILD_STAMP[] = __DATE__ " " __TIME__;
