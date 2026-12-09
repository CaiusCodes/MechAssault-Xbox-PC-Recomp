#include "trust_store.h"

#include <mutex>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>
#else
#include <fstream>
#include <sstream>
#endif

namespace online {
namespace {

const char *const kCloudflareRoots[] = {
#include "cloudflare_roots.inc"
};

#ifdef _WIN32
std::string SystemRoots() {
	std::string pem;
	HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
	if (!store)
		return pem;
	for (PCCERT_CONTEXT cert = nullptr; (cert = CertEnumCertificatesInStore(store, cert)) != nullptr;) {
		DWORD size = 0;
		if (!CryptBinaryToStringA(cert->pbCertEncoded, cert->cbCertEncoded, CRYPT_STRING_BASE64HEADER, nullptr, &size))
			continue;
		std::string one(size, '\0');
		if (!CryptBinaryToStringA(cert->pbCertEncoded, cert->cbCertEncoded, CRYPT_STRING_BASE64HEADER, one.data(), &size))
			continue;
		one.resize(size);
		pem += one;
	}
	CertCloseStore(store, 0);
	return pem;
}
#else
std::string SystemRoots() {
	// Where the common distributions keep their bundle (SteamOS: the first).
	for (const char *path : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
	                         "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"}) {
		std::ifstream file(path, std::ios::binary);
		if (!file)
			continue;
		std::ostringstream text;
		text << file.rdbuf();
		return text.str();
	}
	return {};
}
#endif

} // namespace

const std::string &TrustedRoots() {
	static std::once_flag once;
	static std::string pem;
	std::call_once(once, [] {
		pem = SystemRoots();
		for (const char *root : kCloudflareRoots) {
			pem += '\n';
			pem += root;
		}
	});
	return pem;
}

} // namespace online
