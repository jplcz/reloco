// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tls_keychain.hpp
 * @brief Lets an `openssl_tls` client (`tls_openssl.hpp`) trust the certificates that macOS or iOS does. OpenSSL knows
 * nothing of them itself. It needs OpenSSL 3; link the frameworks `Security` and `CoreFoundation`.
 *
 * @code
 * auto client = io::keychain_client();                            // result<openssl_tls>
 * @endcode
 *
 * The system decides about each server's certificate and name, without using the network, so it neither fetches missing
 * certificates nor asks whether one was revoked. What `trust()` adds is trusted too.
 */

#if defined(__APPLE__) && !defined(RELOCO_KERNEL)

#include "../allocator.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "tls_openssl.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include <climits>
#include <cstring>

namespace reloco::io {

namespace detail::keychain {

/** @brief Releases what a function named `Create` or `Copy` gave. */
template <typename Ref> class owned {
public:
  explicit owned(Ref ref) noexcept : ref_(ref) {}
  owned(const owned &) = delete;
  owned &operator=(const owned &) = delete;
  ~owned() {
    if (ref_ != nullptr) {
      RELOCO_UNSAFE("the reference is this object's own") { ::CFRelease(ref_); }
    }
  }
  [[nodiscard]] Ref get() const noexcept { return ref_; }

private:
  Ref ref_;
};

/** @brief Adds @p cert to @p to. */
RELOCO_UNSAFE("both are valid or null")
[[nodiscard]] inline bool add(CFMutableArrayRef to, ::X509 *cert) noexcept {
  RELOCO_UNSAFE("OpenSSL allocates the bytes, which are copied and freed here; the array keeps its own reference") {
    unsigned char *der = nullptr;
    const int size = cert != nullptr && to != nullptr ? ::i2d_X509(cert, &der) : -1;
    if (size <= 0) {
      return false;
    }
    const owned<CFDataRef> data(::CFDataCreate(kCFAllocatorDefault, der, size));
    ::OPENSSL_free(der);
    const owned<SecCertificateRef> made(
        data.get() != nullptr ? ::SecCertificateCreateWithData(kCFAllocatorDefault, data.get()) : nullptr);
    if (made.get() == nullptr) {
      return false;
    }
    ::CFArrayAppendValue(to, made.get());
    return true;
  }
}

/** @brief Whether the system trusts the certificate that @p c is about, for the host its connection is to. */
RELOCO_UNSAFE("c is what OpenSSL gives a verification callback")
[[nodiscard]] inline bool trusts(::X509_STORE_CTX *c) noexcept {
  RELOCO_UNSAFE("as this function's contract says; each Create is released by an owned") {
    const owned<CFMutableArrayRef> chain(::CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks));
    if (!add(chain.get(), ::X509_STORE_CTX_get0_cert(c))) {
      return false;
    }
    STACK_OF(X509) *const others = ::X509_STORE_CTX_get0_untrusted(c);
    for (int i = 0; i < sk_X509_num(others); ++i) {
      (void)add(chain.get(), sk_X509_value(others, i)); // without it the system may still find a way
    }
    char *const address = ::X509_VERIFY_PARAM_get1_ip_asc(::X509_STORE_CTX_get0_param(c));
    // Not the host name in the parameters: OpenSSL may keep that without a NUL. A client session always sends the name
    // it checks.
    const auto *const ssl =
        static_cast<const ::SSL *>(::X509_STORE_CTX_get_ex_data(c, ::SSL_get_ex_data_X509_STORE_CTX_idx()));
    const char *const host = address != nullptr ? address
                             : ssl != nullptr   ? ::SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name)
                                                : nullptr;
    const owned<CFStringRef> name(
        host != nullptr ? ::CFStringCreateWithCString(kCFAllocatorDefault, host, kCFStringEncodingUTF8) : nullptr);
    ::OPENSSL_free(address);
    if (name.get() == nullptr) {
      return false; // never without a name to compare
    }
    const owned<SecPolicyRef> policy(::SecPolicyCreateSSL(true, name.get()));
    SecTrustRef raw = nullptr;
    if (policy.get() == nullptr || ::SecTrustCreateWithCertificates(chain.get(), policy.get(), &raw) != errSecSuccess) {
      return false;
    }
    const owned<SecTrustRef> trust(raw);
    // It would hold up the reactor's thread.
    return ::SecTrustSetNetworkFetchAllowed(trust.get(), false) == errSecSuccess &&
           ::SecTrustEvaluateWithError(trust.get(), nullptr);
  }
}

inline int verify(::X509_STORE_CTX *c, void *) noexcept {
  RELOCO_UNSAFE("OpenSSL calls this with a context to verify") {
    if (trusts(c)) {
      ::X509_STORE_CTX_set_error(c, X509_V_OK);
      return 1;
    }
    return ::X509_verify_cert(c); // what trust() added; without any it sets the error
  }
}

} // namespace detail::keychain

/** @brief Settings for a client that trusts the certificates that the system does. */
[[nodiscard]] inline result<openssl_tls>
keychain_client(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
  auto made = openssl_tls::client_without_trust(alloc);
  if (made) {
    RELOCO_UNSAFE("the callback needs nothing but what OpenSSL gives it") {
      ::SSL_CTX_set_cert_verify_callback(made->native(), &detail::keychain::verify, nullptr);
    }
  }
  return made;
}

} // namespace reloco::io

#endif // defined(__APPLE__) && !defined(RELOCO_KERNEL)
