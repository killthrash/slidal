#include "core/text_collation.h"

#include <windows.h>

#include <string>

namespace slidal {

namespace {

std::wstring widen(std::string_view text)
{
    if (text.empty())
        return {};

    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0)
        return {};

    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        length);
    return wide;
}

} // namespace

struct TextCollator::Impl {
    std::wstring locale;
};

TextCollator::TextCollator(std::string locale)
    : impl_(std::make_unique<Impl>())
{
    impl_->locale = widen(locale);
}

TextCollator::~TextCollator() = default;

int TextCollator::compare(std::string_view lhs, std::string_view rhs) const
{
    const std::wstring left  = widen(lhs);
    const std::wstring right = widen(rhs);

    const int result = CompareStringEx(impl_->locale.empty() ? LOCALE_NAME_USER_DEFAULT
                                                             : impl_->locale.c_str(),
                                       NORM_IGNORECASE | NORM_LINGUISTIC_CASING, left.c_str(),
                                       static_cast<int>(left.size()), right.c_str(),
                                       static_cast<int>(right.size()), nullptr, nullptr, 0);
    if (result == 0)
        return lhs == rhs ? 0 : (lhs < rhs ? -1 : 1);
    return result - 2;
}

} // namespace slidal
