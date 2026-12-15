#include "AIPrintAssistantCredentials.hpp"

#include <stdexcept>
#include <openssl/sha.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/secretstore.h>

namespace Slic3r::AIPrintAssistant {
static std::string digest_hex(const char* data, size_t size)
{
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(data), size, digest);
    static constexpr char HEX[] = "0123456789abcdef";
    std::string hash;
    hash.reserve(2 * SHA256_DIGEST_LENGTH);
    for (const auto byte : digest) {
        hash += HEX[byte >> 4];
        hash += HEX[byte & 15];
    }
    return hash;
}

std::string custom_provider_slot(const CustomProvider& provider)
{
    // Bind secrets and view consent to the actual destination, even if a
    // configuration file is edited outside the assistant.
    const std::string endpoint = custom_endpoint(provider.endpoint);
    return provider.id + "_" + digest_hex(endpoint.data(), endpoint.size());
}

namespace {
#if wxUSE_SECRETSTORE
wxString credential_service(const std::string& slot, const std::string& profile)
{
    // Launchers can spell the same profile with relative paths or different
    // separators. Normalize it so a restart still addresses the same secret.
    auto directory = wxFileName::DirName(wxString::FromUTF8(profile));
    directory.Normalize(wxPATH_NORM_DOTS | wxPATH_NORM_ABSOLUTE);
    auto path = directory.GetPath(wxPATH_GET_VOLUME, wxPATH_UNIX);
#ifdef _WIN32
    path.MakeLower();
#endif
    const auto    normalized = path.ToUTF8();
    const auto service = "Snorca/AIPrintAssistant/" + slot + "/" + digest_hex(normalized.data(), normalized.length());
    return wxString::FromUTF8(service);
}
#endif
} // namespace

std::optional<std::string> find_api_key(const std::string& slot, const std::string& profile)
{
#if wxUSE_SECRETSTORE
    wxLogNull     quiet;
    auto          store = wxSecretStore::GetDefault();
    wxString      username;
    wxSecretValue secret;
    if (store.IsOk() && store.Load(credential_service(slot, profile), username, secret))
        return secret.GetSize() ? std::string(static_cast<const char*>(secret.GetData()), secret.GetSize()) : std::string();
#endif
    return std::nullopt;
}

std::string load_api_key(const std::string& slot, const std::string& profile)
{
    if (auto key = find_api_key(slot, profile))
        return *key;
    throw std::runtime_error("The saved assistant API key could not be loaded. Unlock the operating system credential store or enter the "
                             "key again in Settings.");
}

void save_api_key(const std::string& slot, const std::string& profile, const std::string& key)
{
#if wxUSE_SECRETSTORE
    wxLogNull quiet;
    auto      store = wxSecretStore::GetDefault();
    if (store.IsOk()) {
        const auto service = credential_service(slot, profile);
        if (key.empty()) {
            // Replace first: Delete alone cannot distinguish an absent entry
            // from a locked store. Even a failed deletion must not retain a key.
            if (store.Save(service, "API key", wxSecretValue(wxString())) && store.Delete(service))
                return;
        } else if (store.Save(service, "API key", wxSecretValue(key.size(), key.data())))
            return;
    }
#endif
    throw std::runtime_error(
        "The assistant API key could not be saved. Enable or unlock the operating system credential store and try again.");
}

} // namespace Slic3r::AIPrintAssistant
