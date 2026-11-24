#include "core/text_collation.h"

#include <algorithm>
#include <glib.h>
#include <locale.h>
#include <utility>

namespace slidal
{

namespace
{

locale_t open_collation_locale(std::string locale)
{
    constexpr int categories = LC_COLLATE_MASK | LC_CTYPE_MASK;
    if (!locale.empty()) {
        if (auto requested = newlocale(categories, locale.c_str(), nullptr))
            return requested;

        std::replace(locale.begin(), locale.end(), '-', '_');
        locale += ".UTF-8";
        if (auto requested = newlocale(categories, locale.c_str(), nullptr))
            return requested;
    }

    if (auto system = newlocale(categories, "", nullptr))
        return system;
    return newlocale(categories, "C", nullptr);
}

} // namespace

struct TextCollator::Impl {
    locale_t locale{};

    ~Impl()
    {
        if (locale)
            freelocale(locale);
    }
};

TextCollator::TextCollator(std::string locale)
    : impl_(std::make_unique<Impl>())
{
    impl_->locale = open_collation_locale(std::move(locale));
}

TextCollator::~TextCollator() = default;

int TextCollator::compare(std::string_view lhs, std::string_view rhs) const
{
    if (lhs.empty() || rhs.empty())
        return lhs.compare(rhs);

    const bool left_valid = g_utf8_validate(lhs.data(), lhs.size(), nullptr);
    const bool right_valid = g_utf8_validate(rhs.data(), rhs.size(), nullptr);

    if (left_valid != right_valid)
        return left_valid ? -1 : 1;
    if (!left_valid)
        return lhs.compare(rhs);

    const std::unique_ptr<gchar, decltype(&g_free)> left{
        g_utf8_casefold(lhs.data(), lhs.size()), g_free};
    const std::unique_ptr<gchar, decltype(&g_free)> right{
        g_utf8_casefold(rhs.data(), rhs.size()), g_free};

    const auto previous = impl_->locale ? uselocale(impl_->locale) : nullptr;
    if (!previous)
        return g_strcmp0(left.get(), right.get());

    const int result = g_utf8_collate(left.get(), right.get());
    uselocale(previous);
    return result;
}

} // namespace slidal
