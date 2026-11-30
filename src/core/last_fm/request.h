#pragma once

#include <simdjson.h>

#include <map>
#include <string>

namespace slidal::last_fm
{

using Parameters = std::map<std::string, std::string>;

[[nodiscard]] bool request(simdjson::dom::parser &parser, simdjson::dom::element &root,
                           Parameters params, bool post, long &status);

}
