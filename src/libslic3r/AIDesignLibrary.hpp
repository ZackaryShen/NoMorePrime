#pragma once

#include <string>
#include <nlohmann/json.hpp>

namespace Slic3r::AIPrintAssistant {

// Empty query lists names and signatures. A name or keyword query also returns
// the placement convention, parameter limits and runnable examples.
const std::string& design_component_guide();
nlohmann::json     design_component_schema();
nlohmann::json     list_design_components(const nlohmann::json& arguments);

// Up to two high-confidence module records for the current design prompt.
// Does not run code or fetch anything.
nlohmann::json design_component_hints(const std::string& prompt);

// Curated, runnable examples returned in generate_model's argument format.
nlohmann::json design_reference_schema();
nlohmann::json search_design_references(const nlohmann::json& arguments);

// Only for the worker's temporary file, after normal code validation. Stored source and line
// numbers remain those of the original program, including when rebuilding an edited part.
std::string with_design_components(const std::string& code);

} // namespace Slic3r::AIPrintAssistant
