#pragma once

#include "thunder/export.hpp"

#include <cstdint>
#include <string>
#include <vector>

#include "thunder/image.hpp"
#include "thunder/wrapper_result.hpp"

namespace thunder {
    /**
     * Outcome of one input item. Numeric values are part of the Vortex-facing
     * contract (they cross JNI and Lua): never renumber, only append.
     */
    enum class ItemStatus : uint8_t {
        /** The task finished and produced its outputs. */
        Ok = 0,
        /** The task threw (corrupt image, parameters rejected by OpenCV, ...). */
        Failed = 1,
        /** The task exceeded the task timeout and was abandoned. */
        TimedOut = 2
    };

    /** Name given to an unnamed WrapperResult::fromData() value. */
    inline constexpr const char *kDefaultDataName = "result";

    /**
     * Everything produced for ONE input item.
     *
     * An item is always present in ScriptResult::items, success or not, so
     * `items[i]` is the answer for input `i`. A failed item has no outputs
     * and carries the reason in `error`.
     */
    struct THUNDER_API ItemResult {
        /** Position of this item in the original input list. */
        int index = -1;
        ItemStatus status = ItemStatus::Failed;
        /**
         * Output images, in the order the operation produced them. Usually
         * exactly one; zero for data-only ops (histogram), several for
         * variable-arity ops (split).
         */
        std::vector<Image> images;
        /** Named outputs. An unnamed value is stored under kDefaultDataName. */
        std::vector<NamedData> data;
        /** Failure reason; empty when status == Ok. */
        std::string error;

        [[nodiscard]] bool ok() const noexcept { return status == ItemStatus::Ok; }

        /** First output image, or nullptr if there is none (failed or data-only item). */
        [[nodiscard]] const Image *primaryImage() const noexcept {
            return images.empty() ? nullptr : &images.front();
        }
    };

    /**
     * Result of a whole job (a dispatch/batch call, later a script run).
     *
     * Contract:
     *  - items.size() == number of inputs, and items[i].index == i.
     *    Positional pairing with the input list is always valid.
     *  - succeeded / failed are derived from items, sorted ascending, and
     *    together contain every index exactly once. (TimedOut counts as failed.)
     *  - It is a plain value type; it does not own the images it refers to.
     *    Ownership of the underlying registry slots is a separate concern.
     *
     * Changing this shape is a version-breaking change of the public API.
     */
    struct THUNDER_API ScriptResult {
        std::vector<ItemResult> items;
        std::vector<int> succeeded;
        std::vector<int> failed;

        /** Rebuilds succeeded/failed from items. Call after filling items. */
        void finalize() {
            succeeded.clear();
            failed.clear();
            for (const ItemResult &item: items) {
                (item.ok() ? succeeded : failed).push_back(item.index);
            }
        }
    };

    /**
     * Normalizes a task's WrapperResult into a successful ItemResult. This is
     * the single place that decides how the four WrapperResult shapes map
     * onto the item: image, then images; unnamed data, then named outputs.
     */
    inline ItemResult makeSuccessItem(const int index, const WrapperResult &r) {
        ItemResult item;
        item.index = index;
        item.status = ItemStatus::Ok;
        if (r.hasImage()) item.images.push_back(r.image());
        if (r.hasImages()) item.images.insert(item.images.end(), r.images().begin(), r.images().end());
        if (r.hasData()) item.data.push_back(NamedData{kDefaultDataName, r.data()});
        if (r.hasOutputs()) item.data.insert(item.data.end(), r.outputs().begin(), r.outputs().end());
        return item;
    }

} // namespace thunder
