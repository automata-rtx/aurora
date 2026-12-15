#pragma once

#include <aurora/rmlui.hpp>
#include <RmlUi/Core/RenderInterface.h>

#include <optional>
#include <string_view>

namespace aurora::rmlui {

std::optional<RuntimeTexture> load_runtime_texture(std::string_view source);

// The upload callback consumes premultiplied RGBA8 before the source storage expires.
using TextureUpload = std::function<Rml::TextureHandle(Rml::Span<const Rml::byte>, Rml::Vector2i, bool generateMips)>;
Rml::TextureHandle load_ui_texture(Rml::Vector2i& dimensions, const Rml::String& source, const TextureUpload& upload);

} // namespace aurora::rmlui
