#pragma once

#include <array>
#include <string>
#include <vector>
#include "libslic3r/AIPrintAssistant.hpp"

namespace Slic3r::AIPrintAssistant {

// Gateway is Snapmaker's internal AI gateway: one OpenAI-compatible endpoint
// and key that relays to DeepSeek and BigModel models. It is only reachable on
// the company network.
enum class Provider { OpenRouter, Anthropic, BigModel, BigModelCodingPlan, DeepSeek, Gateway, Custom, Qwen, Kimi };
inline constexpr Provider                DEFAULT_PROVIDER = Provider::Gateway;
// Built-in routes in display order. Saved custom profiles have their own IDs.
inline constexpr std::array<Provider, 8> PROVIDERS = {
    Provider::Gateway, Provider::OpenRouter, Provider::Anthropic, Provider::BigModel,
    Provider::BigModelCodingPlan, Provider::DeepSeek, Provider::Qwen, Provider::Kimi
};
inline constexpr bool is_bigmodel(Provider provider) { return provider == Provider::BigModel || provider == Provider::BigModelCodingPlan; }
inline constexpr bool uses_chat_completions(Provider provider) { return provider != Provider::Anthropic; }
// These routes can return reasoning_content for replay on later turns.
inline constexpr bool uses_reasoning_content(Provider provider)
{
    return is_bigmodel(provider) || provider == Provider::DeepSeek || provider == Provider::Gateway ||
           provider == Provider::Qwen || provider == Provider::Kimi;
}
// The API a request ends up at, which decides its thinking parameters. Through
// the gateway the model name tells.
enum class Upstream { Other, BigModel, DeepSeek };
Upstream upstream(Provider provider, const std::string& model);

struct ProviderInfo
{
    const char* name;
    const char* endpoint;
    const char* default_model;
};

struct CustomProvider
{
    std::string id, name, endpoint, model;
};

std::string new_custom_provider_id();
// Return the complete Chat Completions URL. Invalid or insecure routes throw.
std::string custom_endpoint(const std::string& url);
bool        custom_key_optional(const std::string& endpoint);
// Only non-secret settings belong here. The OS credential service uses the profile ID.
std::vector<CustomProvider> parse_custom_providers(const std::string& text);
std::string                serialize_custom_providers(const std::vector<CustomProvider>& profiles);

ProviderInfo provider_info(Provider provider);
// Only the tested route may retry with a larger completion allowance.
bool supports_reasoning_recovery(Provider provider, const std::string& model);
// Stable storage identifier, independent of display name and dropdown ordering.
const char* provider_id(Provider provider);
// Throws unless the model ID is well formed for the provider.
void validate_model_id(Provider provider, const std::string& model);
// Only display bounded provider/transport diagnostics, never the full response or credentials.
std::string provider_error(
    Provider provider, unsigned status, const std::string& body, const std::string& api_key = {}, const std::string& transport_error = {});

// Busy, overloaded, rate-limited and dropped requests are retried; a rejected
// key, missing credits or an invalid request are not. Status 0 is a network failure.
inline constexpr int MAX_RETRIES = 3;
bool                 retryable_status(unsigned status);
// The same for an error event inside a streamed response.
bool retryable_stream_error(const nlohmann::json& event);
// Seconds before retry number `attempt` (from 0): the provider's Retry-After
// header when it sends one, at most 60, else 2, 5 and 15.
int retry_delay_seconds(int attempt, const std::string& headers);

struct ImageInput
{
    std::string media_type;
    std::string base64;
    int         width  = 0;
    int         height = 0;
};
inline constexpr size_t MAX_IMAGES             = 4;
inline constexpr size_t MAX_IMAGE_BASE64_BYTES = 4 * 1024 * 1024;
nlohmann::json          image_context(const std::vector<ImageInput>& images);
// Check image headers before allocating decoded pixels. Only PNG/JPEG, <=40 MP.
void validate_image_file(const std::string& bytes);

} // namespace Slic3r::AIPrintAssistant
