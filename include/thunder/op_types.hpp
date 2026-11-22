#pragma once
// Tier 2 core data structures — the OP_ID dispatch layer described in
// engine_operations.md §2 ("Passing Parameters to Operations") and §3.2
// ("The Operation Table"). This file is deliberately OpenCV-free: it only
// describes the *shape* of an operation (its schema, its handler contract)
// so it can be unit-tested and reasoned about without pulling in OpenCV or
// linking against any generated Tier 1 wrapper. The actual manifest —
// which OP_IDs exist and which Tier 1 wrapper(s) each one calls — is a
// separate, hand-curated concern (see op_registry_core.cpp for a first,
// real worked example) and "does not exist yet" project-wide per
// engine_operations.md §3.2.
//
// WHY A SEPARATE FILE FROM governor.hpp: Governor::submitBatch() only knows
// about `ImageTask = std::function<WrapperResult()>` — it has no concept of
// OP_ID, parameter bags, or schemas. dispatchOperation() below is the glue:
// it resolves a bag against a schema once per dispatch/batch call, builds
// one ImageTask closure per image, and hands them to Governor. This keeps
// Governor decoupled from what an "operation" even is, matching
// engine_operations.md's framing that Tier 1 and Tier 2 are independent
// layers built from independent manifests.

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "thunder/governor.hpp"
#include "thunder/image.hpp"
#include "thunder/wrapper_result.hpp"

namespace thunder {

class ImageRegistry;

// ---------------------------------------------------------------------------
// OP_ID — extensible enum (engine_operations.md: "adding a new operation is
// a safe minor-version addition"). Explicit values, not auto-increment: a
// later insertion in this list must never renumber an existing OP_ID, since
// that would silently break any already-compiled Lua stub/plugin referring
// to it by value. 0 is reserved as "invalid" the same way ImageHandle
// reserves generation 0.
// ---------------------------------------------------------------------------
enum class OpId : uint32_t {
    Invalid = 0,

    // --- core module -----------------------------------------------------
    ConvertScaleAbs = 1,  // wraps generated::op_CONVERT_SCALE_ABS (see
                           // op_registry_core.cpp) — first real, worked
                           // example end-to-end through this layer.

    // --- imgproc module --------------------------------------------------
    GaussianBlur = 2,
    CvtColor = 3,
    Resize = 4,
    Threshold = 5,
    Flip = 6,
};

// ---------------------------------------------------------------------------
// Named parameter bag (engine_operations.md §2)
// ---------------------------------------------------------------------------

// Mirrors the value types a Lua table entry can realistically hold once
// bridged through sol3: Lua has one numeric type (a double, in the common
// case), strings, and booleans. std::monostate lets a field schema default
// exist before any value has been supplied.
using ParamValue = std::variant<std::monostate, bool, double, std::string>;

enum class ParamType : uint8_t { Bool, Number, String };

// One field's schema entry: its own type, its own default (§2: "Each
// operation's manifest entry declares a default *per field*, not one
// default for the op as a whole"), and optional constraints. `validate` is
// an escape hatch for anything min/max can't express (e.g. "must be odd",
// for a kernel size) — most fields will leave it unset.
struct FieldSchema {
    std::string name;
    ParamType type;
    ParamValue defaultValue;  // must already satisfy `type` and any constraints
    std::optional<double> min;  // Number only; ignored for Bool/String
    std::optional<double> max;
    std::function<bool(const ParamValue&)> validate;
};

// Caller-supplied bag, e.g. from `BLUR({ sigmaX = 2.4 })` in Lua — partial,
// unknown-until-validated. Not to be confused with ResolvedParams below,
// which is what a Tier 1 call actually receives.
using ParamBag = std::unordered_map<std::string, ParamValue>;

// A fully-resolved, fully-validated bag: every schema field present,
// defaulted where the caller didn't specify it, type- and range-checked.
// Typed accessors throw std::out_of_range/bad_variant_access on programmer
// error (asking for a field that isn't in this op's schema, or asking for
// the wrong type) — those are bugs in the Tier 2 handler wiring, not
// caller-facing failures, since resolveParams() already validated
// everything the *caller* supplied.
class ResolvedParams {
public:
    explicit ResolvedParams(ParamBag values) : values_(std::move(values)) {}

    [[nodiscard]] bool getBool(const std::string& key) const {
        return std::get<bool>(values_.at(key));
    }
    [[nodiscard]] double getNumber(const std::string& key) const {
        return std::get<double>(values_.at(key));
    }
    [[nodiscard]] const std::string& getString(const std::string& key) const {
        return std::get<std::string>(values_.at(key));
    }

private:
    ParamBag values_;
};

// Validates `supplied` against `schema` and returns a fully-resolved bag.
// Per engine_operations.md §2: "Validation happens before scheduling... An
// unknown key or wrong type is rejected at the dispatch/batch call itself,
// not discovered later as a bad result coming back from a worker thread."
// Throws std::invalid_argument on any violation — unknown key, wrong type,
// out-of-range, or a failed custom validator.
inline ResolvedParams resolveParams(const ParamBag& supplied, const std::vector<FieldSchema>& schema) {
    for (const auto& [key, value] : supplied) {
        (void)value;
        const bool known = std::any_of(schema.begin(), schema.end(),
                                        [&](const FieldSchema& f) { return f.name == key; });
        if (!known) {
            throw std::invalid_argument("resolveParams(): unknown parameter '" + key + "'");
        }
    }

    ParamBag resolved;
    resolved.reserve(schema.size());
    for (const auto& field : schema) {
        const auto it = supplied.find(field.name);
        ParamValue value = (it != supplied.end()) ? it->second : field.defaultValue;

        switch (field.type) {
            case ParamType::Bool:
                if (!std::holds_alternative<bool>(value)) {
                    throw std::invalid_argument("resolveParams(): '" + field.name + "' must be a bool");
                }
                break;
            case ParamType::Number: {
                if (!std::holds_alternative<double>(value)) {
                    throw std::invalid_argument("resolveParams(): '" + field.name + "' must be a number");
                }
                const double n = std::get<double>(value);
                if (field.min && n < *field.min) {
                    throw std::invalid_argument("resolveParams(): '" + field.name + "' below minimum");
                }
                if (field.max && n > *field.max) {
                    throw std::invalid_argument("resolveParams(): '" + field.name + "' above maximum");
                }
                break;
            }
            case ParamType::String:
                if (!std::holds_alternative<std::string>(value)) {
                    throw std::invalid_argument("resolveParams(): '" + field.name + "' must be a string");
                }
                break;
        }

        if (field.validate && !field.validate(value)) {
            throw std::invalid_argument("resolveParams(): '" + field.name + "' failed validation");
        }
        resolved.emplace(field.name, std::move(value));
    }
    return ResolvedParams(std::move(resolved));
}

// ---------------------------------------------------------------------------
// The Operation Table (engine_operations.md §3.2)
// ---------------------------------------------------------------------------

// A handler unpacks a resolved bag and calls into the corresponding Tier 1
// wrapper(s). Takes a single-element images vector by convention: Tier 2
// ops are, by construction, the per-image-shaped subset of Tier 1 (see the
// curation note below) — an op that genuinely needs two *different* images
// as distinct operands (op_ADD, op_ABSDIFF, ...) isn't a dispatch/batch
// candidate at all and stays Tier-1-only, called directly inside launch{}
// where the developer picks both operands explicitly.
using OperationHandler = std::function<WrapperResult(const std::vector<Image>&, ImageRegistry&, const ResolvedParams&)>;

struct OperationDescriptor {
    OpId id = OpId::Invalid;
    std::string name;
    std::vector<FieldSchema> schema;
    OperationHandler handler;
};

class OperationRegistry {
public:
    void registerOp(OperationDescriptor descriptor) {
        if (ops_.find(descriptor.id) != ops_.end()) {
            throw std::invalid_argument("OperationRegistry: duplicate OP_ID");
        }
        for (const auto& [id, op] : ops_) {
            if (op.name == descriptor.name) {
                throw std::invalid_argument("OperationRegistry: duplicate operation name");
            }
        }
        // Validate schema defaults satisfying their own constraints.
        // If they don't, resolveParams will throw std::invalid_argument.
        resolveParams({}, descriptor.schema);

        const OpId id = descriptor.id;
        ops_.emplace(id, std::move(descriptor));
    }

    [[nodiscard]] bool contains(OpId id) const { return ops_.find(id) != ops_.end(); }

    [[nodiscard]] const OperationDescriptor& at(OpId id) const {
        const auto it = ops_.find(id);
        if (it == ops_.end()) {
            throw std::out_of_range("OperationRegistry: OP_ID not registered");
        }
        return it->second;
    }

private:
    std::unordered_map<OpId, OperationDescriptor> ops_;
};

// ---------------------------------------------------------------------------
// The glue to Governor::submitBatch()
// ---------------------------------------------------------------------------

// engine.dispatch(images, OP_ID(params)) / engine.batch(images, OP_ID(params))
// both end up here. One ParamBag applies to every image in the call (not
// per image — see the FieldSchema comment above), resolved exactly once,
// then fanned out into one Governor::ImageTask per image.
//
// `imageRegistry` is a shared_ptr on purpose: every task holds a copy, so the
// registry stays alive for as long as any task of this call is still running.
// A task abandoned after a timeout can outlive the engine that created it; with
// a plain reference it would touch a destroyed registry when it finally wakes.
inline ResultHandle dispatchOperation(Governor& governor,
                                       const OperationRegistry& registry,
                                       OpId id,
                                       const std::vector<Image>& images,
                                       std::shared_ptr<ImageRegistry> imageRegistry,
                                       const ParamBag& params = {}) {
    const OperationDescriptor& descriptor = registry.at(id);
    const ResolvedParams resolved = resolveParams(params, descriptor.schema);
    const OperationHandler handler = descriptor.handler;  // copied — see lifetime note below

    std::vector<Governor::ImageTask> tasks;
    tasks.reserve(images.size());
    for (const Image& image : images) {
        // `handler`, `resolved` and `imageRegistry` are captured by value: each
        // task must outlive this function call (they run on worker threads
        // later), so nothing here may reference `registry` or `descriptor` by
        // pointer/reference once dispatchOperation() returns.
        tasks.push_back([handler, image, imageRegistry, resolved]() -> WrapperResult {
            return handler(std::vector<Image>{image}, *imageRegistry, resolved);
        });
    }
    return governor.submitBatch(std::move(tasks));
}

}  // namespace thunder