#include "agent/tool_validation.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace pi::agent::detail {
namespace {

constexpr const char* kRootPath = "root";

struct ValidationError {
    std::string path;
    std::string message;
};

// Inspect every schema node before coercion, including unused properties and
// union branches. A successful branch must not mask a malformed constraint.
constexpr std::size_t maxSchemaDepth = 64;

std::optional<ValidationError> checkSchema(const nlohmann::json& schema,
                                           const std::string& path,
                                           std::size_t depth) {
    using Json = nlohmann::json;
    if (depth > maxSchemaDepth) return ValidationError{path, "schema nesting exceeds 64"};
    if (!schema.is_object()) return ValidationError{path, "expected a schema object"};

    for (auto it = schema.begin(); it != schema.end(); ++it) {
        const auto& key = it.key();
        const auto& rule = it.value();
        const auto child = path + "." + key;
        const ValidationError invalid{child, "invalid schema constraint"};
        if (key == "type") {
            const auto validType = [](const Json& type) {
                return type == "object" || type == "array" || type == "string" || type == "number" ||
                       type == "integer" || type == "boolean" || type == "null";
            };
            if (rule.is_array()) {
                if (rule.empty() || !std::all_of(rule.begin(), rule.end(), validType)) return invalid;
            } else if (!validType(rule)) {
                return invalid;
            }
        } else if (key == "properties") {
            if (!rule.is_object()) return invalid;
            for (auto property = rule.begin(); property != rule.end(); ++property) {
                if (auto error = checkSchema(*property, child + "." + property.key(), depth + 1)) return error;
            }
        } else if (key == "additionalProperties" || (key == "items" && !rule.is_array())) {
            if (key == "additionalProperties" && rule.is_boolean()) continue;
            if (auto error = checkSchema(rule, child, depth + 1)) return error;
        } else if (key == "items" || key == "anyOf" || key == "oneOf" || key == "allOf") {
            if (!rule.is_array() || rule.empty()) return invalid;
            for (std::size_t i = 0; i < rule.size(); ++i) {
                if (auto error = checkSchema(rule[i], child + "." + std::to_string(i), depth + 1)) return error;
            }
        } else if (key == "required") {
            if (!rule.is_array()) return invalid;
            for (const auto& name : rule) {
                if (!name.is_string()) return invalid;
            }
        } else if (key == "enum") {
            if (!rule.is_array() || rule.empty()) return invalid;
        } else if (key == "minimum" || key == "maximum") {
            if (!rule.is_number() || !std::isfinite(rule.get<double>())) return invalid;
        } else if (key == "minLength" || key == "maxLength" || key == "minItems" || key == "maxItems") {
            if (!rule.is_number_integer() || rule < 0) return invalid;
        } else if (key == "pattern") {
            if (!rule.is_string()) return invalid;
            try {
                static_cast<void>(std::regex(rule.get<std::string>()));
            } catch (const std::regex_error&) {
                return ValidationError{child, "invalid schema pattern"};
            }
        } else if (key != "const" && key != "title" && key != "description" && key != "default" &&
                   key != "examples" && key != "$comment" && key != "readOnly" && key != "writeOnly" &&
                   key != "deprecated") {
            return ValidationError{child, "unsupported schema keyword"};
        }
    }
    return std::nullopt;
}

// Match the pinned TypeBox length semantics for combining marks, variation
// selectors, joined emoji and regional pairs. Input is a JSON UTF-8 string.
std::size_t characterCount(const std::string& text) {
    const auto regional = [](unsigned cp) { return cp >= 0x1F1E6 && cp <= 0x1F1FF; };
    std::size_t count = 0;
    bool join = false;
    bool flag = false;
    for (std::size_t i = 0; i < text.size();) {
        unsigned cp = static_cast<unsigned char>(text[i++]);
        if (cp >= 0x80) {
            const unsigned extra = cp < 0xE0 ? 1 : (cp < 0xF0 ? 2 : 3);
            cp &= 0x7FU >> (extra + 1);
            for (unsigned j = 0; j < extra && i < text.size(); ++j) {
                cp = (cp << 6) | (static_cast<unsigned char>(text[i++]) & 0x3FU);
            }
        }
        if (join) {
            join = false;
            continue;
        }
        if (count && ((cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
                      (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0xFE20 && cp <= 0xFE2F) ||
                      (cp >= 0xFE00 && cp <= 0xFE0F))) continue;
        if (count && cp == 0x200D && i < text.size()) {
            join = true;
            continue;
        }
        if (flag && regional(cp)) {
            flag = false;
            continue;
        }
        flag = regional(cp);
        ++count;
    }
    return count;
}

std::vector<std::string> schemaTypes(const nlohmann::json& schema) {
    std::vector<std::string> types;
    if (!schema.is_object()) return types;
    const auto it = schema.find("type");
    if (it == schema.end()) return types;
    if (it->is_string()) {
        types.push_back(it->get<std::string>());
    } else if (it->is_array()) {
        for (const auto& entry : *it) {
            if (entry.is_string()) types.push_back(entry.get<std::string>());
        }
    }
    return types;
}

bool matchesJsonType(const nlohmann::json& value, const std::string& type) {
    if (type == "number") return value.is_number();
    if (type == "integer") {
        if (value.is_number_integer() || value.is_number_unsigned()) return true;
        if (value.is_number_float()) {
            const double number = value.get<double>();
            return std::floor(number) == number;
        }
        return false;
    }
    if (type == "boolean") return value.is_boolean();
    if (type == "string") return value.is_string();
    if (type == "null") return value.is_null();
    if (type == "array") return value.is_array();
    if (type == "object") return value.is_object();
    return false;
}

nlohmann::json coercePrimitiveByType(const nlohmann::json& value, const std::string& type) {
    if (type == "number") {
        if (value.is_null()) return 0;
        if (value.is_string()) {
            const std::string text = value.get<std::string>();
            if (text.find_first_not_of(" \t\r\n") != std::string::npos) {
                try {
                    std::size_t consumed = 0;
                    const double parsed = std::stod(text, &consumed);
                    if (consumed == text.size()) return parsed;
                } catch (const std::exception&) {
                }
            }
        }
        if (value.is_boolean()) return value.get<bool>() ? 1 : 0;
        return value;
    }
    if (type == "integer") {
        if (value.is_null()) return 0;
        if (value.is_string()) {
            const std::string text = value.get<std::string>();
            if (text.find_first_not_of(" \t\r\n") != std::string::npos) {
                try {
                    std::size_t consumed = 0;
                    const long long parsed = std::stoll(text, &consumed);
                    if (consumed == text.size()) return parsed;
                } catch (const std::exception&) {
                }
            }
        }
        if (value.is_boolean()) return value.get<bool>() ? 1 : 0;
        return value;
    }
    if (type == "boolean") {
        if (value.is_null()) return false;
        if (value.is_string()) {
            if (value.get<std::string>() == "true") return true;
            if (value.get<std::string>() == "false") return false;
        }
        if (value.is_number()) {
            if (value == 1) return true;
            if (value == 0) return false;
        }
        return value;
    }
    if (type == "string") {
        if (value.is_null()) return "";
        if (value.is_number() || value.is_boolean()) {
            if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
            return value.dump();
        }
        return value;
    }
    if (type == "null") {
        if (value.is_string() && value.get<std::string>().empty()) return nullptr;
        if (value.is_number() && value == 0) return nullptr;
        if (value.is_boolean() && value == false) return nullptr;
        return value;
    }
    return value;
}

bool validateValue(const nlohmann::json& value,
                   const nlohmann::json& schema,
                   const std::string& path,
                   std::vector<ValidationError>& errors,
                   std::size_t depth);

bool validateUnion(const nlohmann::json& value,
                   const nlohmann::json& schemas,
                   const std::string& path,
                   std::vector<ValidationError>& errors,
                   std::size_t depth,
                   bool exactlyOne) {
    if (!schemas.is_array()) return false;

    std::size_t matches = 0;
    std::vector<ValidationError> branchErrors;
    for (const auto& candidate : schemas) {
        std::vector<ValidationError> candidateErrors;
        if (validateValue(value, candidate, path, candidateErrors, depth + 1)) {
            ++matches;
        } else {
            branchErrors.insert(branchErrors.end(), candidateErrors.begin(), candidateErrors.end());
        }
        if (!exactlyOne && matches > 0) return true;
    }

    if (exactlyOne) {
        if (matches == 1) return true;
        if (matches == 0) errors.insert(errors.end(), branchErrors.begin(), branchErrors.end());
        errors.push_back({path, "must match exactly one schema in oneOf"});
        return false;
    }

    if (matches > 0) return true;
    errors.insert(errors.end(), branchErrors.begin(), branchErrors.end());
    errors.push_back({path, "must match a schema in anyOf"});
    return false;
}

bool validateValue(const nlohmann::json& value,
                   const nlohmann::json& schema,
                   const std::string& path,
                   std::vector<ValidationError>& errors,
                   std::size_t depth) {
    if (depth > maxSchemaDepth || !schema.is_object()) {
        errors.push_back({path, "invalid schema"});
        return false;
    }

    const std::size_t initialErrorCount = errors.size();

    if (const auto it = schema.find("allOf"); it != schema.end() && it->is_array()) {
        for (const auto& nested : *it) {
            if (!validateValue(value, nested, path, errors, depth + 1)) return false;
        }
    }
    if (const auto it = schema.find("anyOf"); it != schema.end()) {
        if (!validateUnion(value, *it, path, errors, depth, false)) return false;
    }
    if (const auto it = schema.find("oneOf"); it != schema.end()) {
        if (!validateUnion(value, *it, path, errors, depth, true)) return false;
    }

    if (const auto it = schema.find("const"); it != schema.end()) {
        if (value != *it) {
            errors.push_back({path, "must be equal to constant"});
            return false;
        }
    }

    if (const auto it = schema.find("enum"); it != schema.end() && it->is_array()) {
        const bool found = std::any_of(it->begin(), it->end(),
                                       [&](const nlohmann::json& candidate) { return value == candidate; });
        if (!found) {
            errors.push_back({path, "must be equal to one of the allowed values"});
            return false;
        }
    }

    const auto types = schemaTypes(schema);
    if (!types.empty()) {
        const bool matched = std::any_of(types.begin(), types.end(), [&](const std::string& type) {
            return matchesJsonType(value, type);
        });
        if (!matched) {
            std::string expected;
            for (std::size_t index = 0; index < types.size(); ++index) {
                if (index != 0) expected += " or ";
                expected += types[index];
            }
            errors.push_back({path, "must be " + expected});
            return false;
        }
    }

    if (value.is_object()) {
        if (const auto required = schema.find("required");
            required != schema.end() && required->is_array()) {
            std::vector<std::string> missing;
            for (const auto& entry : *required) {
                if (!entry.is_string()) continue;
                const std::string property = entry.get<std::string>();
                if (!value.contains(property)) missing.push_back(property);
            }
            if (!missing.empty()) {
                const std::string firstPath = path.empty() || path == kRootPath
                                                  ? missing.front()
                                                  : path + "." + missing.front();
                std::string message = "must have required properties ";
                for (std::size_t index = 0; index < missing.size(); ++index) {
                    if (index != 0) message += ", ";
                    message += missing[index];
                }
                errors.push_back({firstPath, message});
            }
        }

        const nlohmann::json* properties = nullptr;
        if (const auto it = schema.find("properties");
            it != schema.end() && it->is_object()) {
            properties = &*it;
        }
        if (properties != nullptr) {
            for (auto it = properties->begin(); it != properties->end(); ++it) {
                const auto valueIt = value.find(it.key());
                if (valueIt == value.end()) continue;
                const std::string propertyPath =
                    path.empty() || path == kRootPath ? it.key() : path + "." + it.key();
                validateValue(*valueIt, it.value(), propertyPath, errors, depth + 1);
            }
        }

        if (const auto additional = schema.find("additionalProperties");
            additional != schema.end()) {
            if (additional->is_boolean() && additional->get<bool>() == false) {
                bool hasExtra = false;
                for (auto it = value.begin(); it != value.end(); ++it) {
                    if (properties != nullptr && properties->contains(it.key())) continue;
                    hasExtra = true;
                    const std::string propertyPath =
                        path.empty() || path == kRootPath ? it.key() : path + "." + it.key();
                    errors.push_back({propertyPath, "schema is false"});
                }
                if (hasExtra) {
                    errors.push_back({path.empty() ? std::string(kRootPath) : path,
                                      "must not have additional properties"});
                }
            } else if (additional->is_object()) {
                for (auto it = value.begin(); it != value.end(); ++it) {
                    if (properties != nullptr && properties->contains(it.key())) continue;
                    const std::string propertyPath =
                        path.empty() || path == kRootPath ? it.key() : path + "." + it.key();
                    validateValue(it.value(), *additional, propertyPath, errors, depth + 1);
                }
            }
        }
    }

    if (value.is_array()) {
        if (const auto items = schema.find("items"); items != schema.end()) {
            if (items->is_object()) {
                for (std::size_t index = 0; index < value.size(); ++index) {
                    const std::string itemPath =
                        (path.empty() ? std::string(kRootPath) : path) + "." + std::to_string(index);
                    validateValue(value[index], *items, itemPath, errors, depth + 1);
                }
            } else if (items->is_array()) {
                for (std::size_t index = 0; index < value.size() && index < items->size(); ++index) {
                    const std::string itemPath =
                        (path.empty() ? std::string(kRootPath) : path) + "." + std::to_string(index);
                    validateValue(value[index], (*items)[index], itemPath, errors, depth + 1);
                }
            }
        }
        if (const auto minItems = schema.find("minItems");
            minItems != schema.end() && minItems->is_number_integer()) {
            if (value.size() < minItems->get<std::size_t>()) {
                errors.push_back({path, "must not have fewer than " +
                                           std::to_string(minItems->get<std::size_t>()) + " items"});
            }
        }
        if (const auto maxItems = schema.find("maxItems");
            maxItems != schema.end() && maxItems->is_number_integer()) {
            if (value.size() > maxItems->get<std::size_t>()) {
                errors.push_back({path, "must not have more than " +
                                           std::to_string(maxItems->get<std::size_t>()) + " items"});
            }
        }
    }

    if (value.is_string()) {
        const std::string text = value.get<std::string>();
        if (const auto minLength = schema.find("minLength");
            minLength != schema.end() && minLength->is_number_integer()) {
            if (characterCount(text) < minLength->get<std::size_t>()) {
                errors.push_back({path, "must not have fewer than " +
                                           std::to_string(minLength->get<std::size_t>()) + " characters"});
            }
        }
        if (const auto maxLength = schema.find("maxLength");
            maxLength != schema.end() && maxLength->is_number_integer()) {
            if (characterCount(text) > maxLength->get<std::size_t>()) {
                errors.push_back({path, "must not have more than " +
                                           std::to_string(maxLength->get<std::size_t>()) + " characters"});
            }
        }
        if (const auto pattern = schema.find("pattern");
            pattern != schema.end() && pattern->is_string()) {
            try {
                const std::regex expression(pattern->get<std::string>());
                if (!std::regex_search(text, expression)) {
                    errors.push_back({path, "must match pattern \"" + pattern->get<std::string>() + "\""});
                }
            } catch (const std::regex_error&) {
                errors.push_back({path, "schema pattern cannot be evaluated"});
            }
        }
    }

    if (value.is_number()) {
        const double number = value.get<double>();
        if (const auto minimum = schema.find("minimum");
            minimum != schema.end() && minimum->is_number()) {
            if (number < minimum->get<double>()) {
                errors.push_back({path, "must be >= " + minimum->dump()});
            }
        }
        if (const auto maximum = schema.find("maximum");
            maximum != schema.end() && maximum->is_number()) {
            if (number > maximum->get<double>()) {
                errors.push_back({path, "must be <= " + maximum->dump()});
            }
        }
    }

    return errors.size() == initialErrorCount;
}

nlohmann::json coerceWithSchema(const nlohmann::json& value, const nlohmann::json& schema);

nlohmann::json coerceUnion(const nlohmann::json& value, const nlohmann::json& schemas) {
    if (!schemas.is_array()) return value;
    for (const auto& candidate : schemas) {
        nlohmann::json coerced = coerceWithSchema(value, candidate);
        std::vector<ValidationError> errors;
        if (validateValue(coerced, candidate, kRootPath, errors, 0)) {
            return coerced;
        }
    }
    return value;
}

nlohmann::json coerceWithSchema(const nlohmann::json& value, const nlohmann::json& schema) {
    if (!schema.is_object()) return value;
    nlohmann::json next = value;

    if (const auto allOf = schema.find("allOf");
        allOf != schema.end() && allOf->is_array()) {
        for (const auto& nested : *allOf) {
            next = coerceWithSchema(next, nested);
        }
    }
    if (const auto anyOf = schema.find("anyOf"); anyOf != schema.end()) {
        next = coerceUnion(next, *anyOf);
    }
    if (const auto oneOf = schema.find("oneOf"); oneOf != schema.end()) {
        next = coerceUnion(next, *oneOf);
    }

    const auto types = schemaTypes(schema);
    if (!types.empty()) {
        const bool matched = std::any_of(types.begin(), types.end(), [&](const std::string& type) {
            return matchesJsonType(next, type);
        });
        if (!matched) {
            for (const auto& type : types) {
                const nlohmann::json candidate = coercePrimitiveByType(next, type);
                if (candidate != next) {
                    next = candidate;
                    break;
                }
            }
        }
    }

    const bool wantsObject = std::find(types.begin(), types.end(), "object") != types.end();
    if (wantsObject && next.is_object()) {
        if (const auto properties = schema.find("properties");
            properties != schema.end() && properties->is_object()) {
            for (auto it = next.begin(); it != next.end(); ++it) {
                if (const auto propertySchema = properties->find(it.key());
                    propertySchema != properties->end()) {
                    it.value() = coerceWithSchema(it.value(), *propertySchema);
                }
            }
        }
        if (const auto additional = schema.find("additionalProperties");
            additional != schema.end() && additional->is_object()) {
            for (auto it = next.begin(); it != next.end(); ++it) {
                const bool declared =
                    schema.contains("properties") && schema["properties"].contains(it.key());
                if (!declared) {
                    it.value() = coerceWithSchema(it.value(), *additional);
                }
            }
        }
    }

    const bool wantsArray = std::find(types.begin(), types.end(), "array") != types.end();
    if (wantsArray && next.is_array()) {
        if (const auto items = schema.find("items"); items != schema.end()) {
            if (items->is_object()) {
                for (auto& item : next) {
                    item = coerceWithSchema(item, *items);
                }
            } else if (items->is_array()) {
                for (std::size_t index = 0; index < next.size() && index < items->size(); ++index) {
                    next[index] = coerceWithSchema(next[index], (*items)[index]);
                }
            }
        }
    }

    return next;
}

std::string formatPath(const std::string& path) {
    if (path.empty()) return kRootPath;
    return path;
}

} // namespace

ValidationResult validateToolArguments(const std::string& toolName,
                                       const nlohmann::json& schema,
                                       const nlohmann::json& arguments) {
    ValidationResult result;

    nlohmann::json coerced;
    std::vector<ValidationError> errors;
    if (auto error = checkSchema(schema, kRootPath, 0)) {
        errors.push_back(std::move(*error));
    } else {
        coerced = coerceWithSchema(arguments, schema);
        validateValue(coerced, schema, kRootPath, errors, 0);
    }
    if (errors.empty()) {
        result.ok = true;
        result.value = std::move(coerced);
        return result;
    }

    std::ostringstream stream;
    stream << "Validation failed for tool \"" << toolName << "\":\n";
    for (const auto& error : errors) {
        stream << "  - " << formatPath(error.path) << ": " << error.message << "\n";
    }
    stream << "\nReceived arguments:\n" << arguments.dump(2);
    result.ok = false;
    result.errorMessage = stream.str();
    return result;
}

} // namespace pi::agent::detail
