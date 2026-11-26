#pragma once

#if defined(_WIN32)
  #if defined(Thunder_EXPORTS)
    #define THUNDER_API __declspec(dllexport)
  #else
    #define THUNDER_API __declspec(dllimport)
  #endif
#else
  #if defined(Thunder_EXPORTS)
    #define THUNDER_API __attribute__((visibility("default")))
  #else
    #define THUNDER_API
  #endif
#endif
