#pragma once

// How many times as long as usual a test that times itself may take: a build
// with sanitizers (OMABLEND_SANITIZE) is several times slower.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr int slower = 10;
#else
constexpr int slower = 1;
#endif
