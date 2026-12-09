// Mbed TLS options libdatachannel needs on top of the defaults: its DTLS transport uses the DTLS-SRTP
// extension API even without media (as vcpkg's mbedtls port builds it). Included through
// MBEDTLS_USER_CONFIG_FILE in Mbed TLS and in everything that includes its headers.
#define MBEDTLS_SSL_DTLS_SRTP
