#include "platform.hpp"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <algorithm>
#include <mbedtls/base64.h>
namespace lbx {
std::string systemCertificates() {
    CFArrayRef certificates = nullptr;
    if (SecTrustCopyAnchorCertificates(&certificates) != errSecSuccess || !certificates)
        throw std::runtime_error("Cannot read macOS trust anchors");
    std::string result;
    for (CFIndex i = 0; i < CFArrayGetCount(certificates); i++) {
        auto certificate =
            static_cast<SecCertificateRef>(const_cast<void *>(CFArrayGetValueAtIndex(certificates, i)));
        CFDataRef data = SecCertificateCopyData(certificate);
        if (!data)
            continue;
        size_t length = 0;
        mbedtls_base64_encode(nullptr, 0, &length, CFDataGetBytePtr(data),
                              static_cast<size_t>(CFDataGetLength(data)));
        std::vector<unsigned char> text(length + 1);
        if (mbedtls_base64_encode(text.data(), text.size(), &length, CFDataGetBytePtr(data),
                                  static_cast<size_t>(CFDataGetLength(data))) == 0) {
            result += "-----BEGIN CERTIFICATE-----\n";
            for (size_t offset = 0; offset < length; offset += 64)
                result.append(reinterpret_cast<char *>(text.data() + offset),
                              std::min(size_t(64), length - offset)) += "\n";
            result += "-----END CERTIFICATE-----\n";
        }
        CFRelease(data);
    }
    CFRelease(certificates);
    if (result.empty())
        throw std::runtime_error("macOS trust store contains no roots");
    return result;
}
} // namespace lbx
