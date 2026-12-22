#include "build_stamp.h"

extern "C" const char* RexAppBuildStamp(void) {
  return RENUT_BUILD_STAMP;
}
