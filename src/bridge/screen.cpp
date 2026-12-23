#include "bridge/screen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#include "engine/json.h"

namespace react2ap {
namespace {

namespace fs = std::filesystem;

std::string toLower(std::string_view text) {
    std::string result(text);
    for (char& c : result)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return result;
}

std::string mimeTypeOf(const fs::path& file) {
    // Browsers refuse scripts, style sheets and WebAssembly that come with another type.
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 24> types{{
        {".html", "text/html; charset=utf-8"},
        {".js", "text/javascript; charset=utf-8"},
        {".mjs", "text/javascript; charset=utf-8"},
        {".css", "text/css; charset=utf-8"},
        {".json", "application/json"},
        {".map", "application/json"},
        {".txt", "text/plain; charset=utf-8"},
        {".wasm", "application/wasm"},
        {".svg", "image/svg+xml"},
        {".png", "image/png"},
        {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"},
        {".gif", "image/gif"},
        {".webp", "image/webp"},
        {".avif", "image/avif"},
        {".ico", "image/x-icon"},
        {".woff", "font/woff"},
        {".woff2", "font/woff2"},
        {".ttf", "font/ttf"},
        {".otf", "font/otf"},
        {".mp4", "video/mp4"},
        {".webm", "video/webm"},
        {".mp3", "audio/mpeg"},
        {".wav", "audio/wav"},
    }};
    const auto extension = file.extension().u8string();
    const auto name = toLower({reinterpret_cast<const char*>(extension.data()), extension.size()});
    const auto* found = std::find_if(types.begin(), types.end(), [&](const auto& type) { return type.first == name; });
    return std::string(found == types.end() ? "application/octet-stream" : found->second);
}

uint32_t toPixels(double length) { return static_cast<uint32_t>(std::clamp(std::round(length), 1.0, 65535.0)); }

}  // namespace

std::optional<ScreenFile> readScreenFile(const fs::path& folder, std::string_view urlPath) {
    if (urlPath.empty() || urlPath.front() != '/' || urlPath.find('\\') != std::string_view::npos ||
        urlPath.find('\0') != std::string_view::npos)
        return {};
    urlPath.remove_prefix(1);
    const std::string_view name = urlPath.empty() ? "index.html" : urlPath;
    const fs::path relative(std::u8string(name.begin(), name.end()));
    if (relative.is_absolute() || relative.has_root_name()) return {};

    std::error_code error;
    const auto root = fs::canonical(folder, error);
    if (error) return {};
    const auto file = fs::canonical(root / relative, error);
    if (error || !fs::is_regular_file(file, error)) return {};
    if (std::mismatch(root.begin(), root.end(), file.begin(), file.end()).first != root.end()) return {};

    std::ifstream stream(file, std::ios::binary);
    if (!stream) return {};
    ScreenFile result{{std::istreambuf_iterator<char>(stream), {}}, mimeTypeOf(file)};
    if (stream.bad()) return {};
    return result;
}

std::optional<std::string> localOrigin(std::string_view uri) {
    const auto text = toLower(uri);
    for (const std::string_view host : {"http://127.0.0.1", "http://localhost", "http://[::1]"}) {
        if (!text.starts_with(host)) continue;
        const auto rest = std::string_view(text).substr(host.size());
        const auto end = std::min(rest.find_first_of("/?#"), rest.size());
        const auto port = rest.substr(0, end);
        // Browsers leave the standard port out.
        if (port.empty() || port == ":80") return std::string(host);
        // Anything but digits could name another host, as in "http://127.0.0.1:1@example.com".
        if (port.size() < 2 || port.size() > 6 || port.front() != ':' ||
            port.find_first_not_of("0123456789", 1) != std::string_view::npos)
            return {};
        return std::string(host) + std::string(port);
    }
    return {};
}

std::optional<std::string> readDevServer(const fs::path& resources) {
    std::ifstream file(resources / "dev.json", std::ios::binary);
    if (!file) return {};
    const std::string json{std::istreambuf_iterator<char>(file), {}};
    std::string message;
    const auto parsed = parseJson(json, message);
    if (!parsed || !parsed->getView().isObject() || !parsed->getView().hasObjectMember("url")) return {};
    const auto url = parsed->getView()["url"];
    if (!url.isString() || !localOrigin(url.getString())) return {};
    return std::string(url.getString());
}

bool isExternalLink(std::string_view uri) {
    const auto start = toLower(uri.substr(0, 8));
    return start.starts_with("https://") || start.starts_with("http://") || start.starts_with("mailto:");
}

ScreenSize fitScreen(const UiInfo& ui, ScreenSize wanted) {
    if (!ui.resizable) return {toPixels(ui.width), toPixels(ui.height)};
    const ScreenSize size{toPixels(wanted.width), toPixels(wanted.height)};
    if (!ui.aspectRatio) return size;
    const double ratio = (*ui.aspectRatio)[0] / (*ui.aspectRatio)[1];
    const auto widthFor = toPixels(size.height * ratio);
    const auto heightFor = toPixels(size.width / ratio);
    // Rounding makes only one of the two exact, so either is enough.
    if (size.width == widthFor || size.height == heightFor) return size;
    return size.width > widthFor ? ScreenSize{widthFor, size.height} : ScreenSize{size.width, heightFor};
}

}  // namespace react2ap
