#import <Foundation/Foundation.h>

#include "common/paths.h"

namespace rd {

std::string pathToUtf8(const std::filesystem::path& p) {
  @autoreleasepool {
    NSString* name = [NSString stringWithUTF8String:p.c_str()];  // nil if it isn't UTF-8
    return name ? name.precomposedStringWithCanonicalMapping.UTF8String : p.string();
  }
}

}  // namespace rd
