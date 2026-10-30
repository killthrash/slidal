#pragma once

#include <string>
#include <string_view>

namespace slidal::tidal {

[[nodiscard]] std::string collaborator_share_body(std::string_view playlist_id,
                                                  std::string_view expires_at);
[[nodiscard]] std::string saved_share_body(std::string_view share_id);
[[nodiscard]] std::string share_expiry_iso(int days);
[[nodiscard]] std::string playlist_invite_link(std::string_view playlist_id,
                                                std::string_view code);
[[nodiscard]] std::string extract_invite_code(std::string_view text);

} // namespace slidal::tidal
