/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
/// Additions to the default configuration of the mbedTLS that is fetched
/// for libssh (see CMakeLists.txt).  libssh requires mbedTLS's mutexes.
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD
