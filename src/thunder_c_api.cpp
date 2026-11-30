#include "thunder/engine.hpp"
#include "thunder/image.hpp"
#include "thunder/op_types.hpp"
#include "thunder/script_result.hpp"

#include <iostream>
#include <vector>
#include <unordered_map>
#include <variant>
#include <stdexcept>

#include "thunder/export.hpp"

// Since we are compiling with C++23, we use standard C++ headers and standard linkage.
// The extern "C" block prevents C++ name mangling, and THUNDER_API ensures the symbols
// are exported despite CXX_VISIBILITY_PRESET hidden.

extern "C" {

// 1. Lifecycle
THUNDER_API thunder::Engine* thunder_create_engine() {
    try {
        return new thunder::Engine();
    } catch (const std::exception& e) {
        std::cerr << "Failed to create Thunder engine: " << e.what() << std::endl;
        return nullptr;
    }
}

THUNDER_API void thunder_destroy_engine(thunder::Engine* engine) {
    if (engine) {
        delete engine;
    }
}

THUNDER_API void thunder_init(thunder::Engine* engine) {
    if (!engine) return;
    try {
        // Initialize with default configuration.
        thunder::EngineConfig config;
        engine->initialize(config);
    } catch (const std::exception& e) {
        std::cerr << "Failed to initialize Thunder engine: " << e.what() << std::endl;
    }
}

// 2. Data Handoff
// Returns a pointer to the allocated thunder::Image on the heap.
THUNDER_API thunder::Image* thunder_import_image(thunder::Engine* engine, void* data, int rows, int cols, int type, size_t step) {
    if (!engine || !data) return nullptr;
    try {
        thunder::Image img = engine->importImage(data, rows, cols, type, step);
        return new thunder::Image(img);
    } catch (const std::exception& e) {
        std::cerr << "Failed to import image: " << e.what() << std::endl;
        return nullptr;
    }
}

THUNDER_API void thunder_destroy_image(thunder::Image* image) {
    if (image) {
        delete image;
    }
}

// 3. Execution (Generic Dispatch)
// keys and values must have length param_count
THUNDER_API uint64_t thunder_dispatch_op(thunder::Engine* engine, thunder::Image* image, int op_id, const char** keys, const double* values, int param_count) {
    if (!engine || !image) return 0;
    try {
        std::vector<thunder::Image> images = { *image };
        
        thunder::ParamBag params;
        for (int i = 0; i < param_count; ++i) {
            if (keys[i] != nullptr) {
                params[keys[i]] = values[i];
            }
        }

        thunder::ResultHandle handle = engine->dispatch(images, static_cast<thunder::OpId>(op_id), params);
        return handle.id;
    } catch (const std::exception& e) {
        std::cerr << "Failed to dispatch op " << op_id << ": " << e.what() << std::endl;
        return 0;
    }
}

// 3b. Batch Execution
THUNDER_API uint64_t thunder_dispatch_batch(thunder::Engine* engine, thunder::Image** images, int count, int op_id, const char** keys, const double* values, int param_count) {
    if (!engine || !images || count <= 0) return 0;
    try {
        std::vector<thunder::Image> img_vec;
        img_vec.reserve(count);
        for (int i = 0; i < count; ++i) {
            if (images[i] != nullptr) {
                img_vec.push_back(*images[i]);
            }
        }
        
        thunder::ParamBag params;
        for (int i = 0; i < param_count; ++i) {
            if (keys[i] != nullptr) {
                params[keys[i]] = values[i];
            }
        }

        thunder::ResultHandle handle = engine->dispatch(img_vec, static_cast<thunder::OpId>(op_id), params);
        return handle.id;
    } catch (const std::exception& e) {
        std::cerr << "Failed to dispatch batch op " << op_id << ": " << e.what() << std::endl;
        return 0;
    }
}

// 4. Synchronization & Result Retrieval
// Populates the out_* pointers with the pixel view data.
THUNDER_API bool thunder_wait_and_get_pixels(thunder::Engine* engine, uint64_t handle_id, const uint8_t** out_data, int* rows, int* cols, int* type, size_t* step) {
    if (!engine || handle_id == 0 || !out_data || !rows || !cols || !type || !step) return false;
    
    try {
        thunder::ResultHandle handle{handle_id};
        thunder::ScriptResult result = engine->wait(handle);
        
        if (result.failed.empty() && !result.items.empty()) {
            const thunder::ItemResult& item = result.items.front();
            if (item.ok() && item.primaryImage() != nullptr) {
                // Get the pixels
                thunder::PixelView view = engine->pixels(*item.primaryImage());
                *out_data = view.data;
                *rows = view.rows;
                *cols = view.cols;
                *type = view.type;
                *step = view.step;
                return true;
            }
        } else {
             if (!result.items.empty() && !result.items.front().error.empty()) {
                 std::cerr << "Thunder task failed: " << result.items.front().error << std::endl;
             }
        }
    } catch (const std::exception& e) {
        std::cerr << "Failed to wait and get pixels: " << e.what() << std::endl;
    }
    return false;
}

// 4b. Batch Result Retrieval
THUNDER_API bool thunder_get_batch_item_pixels(thunder::Engine* engine, uint64_t handle_id, int item_index, const uint8_t** out_data, int* rows, int* cols, int* type, size_t* step) {
    if (!engine || handle_id == 0 || item_index < 0 || !out_data || !rows || !cols || !type || !step) return false;
    
    try {
        thunder::ResultHandle handle{handle_id};
        thunder::ScriptResult result = engine->wait(handle);
        
        if (item_index < static_cast<int>(result.items.size())) {
            const thunder::ItemResult& item = result.items[item_index];
            if (item.ok() && item.primaryImage() != nullptr) {
                thunder::PixelView view = engine->pixels(*item.primaryImage());
                *out_data = view.data;
                *rows = view.rows;
                *cols = view.cols;
                *type = view.type;
                *step = view.step;
                return true;
            } else {
                if (!item.error.empty()) {
                    std::cerr << "Thunder item " << item_index << " failed: " << item.error << std::endl;
                }
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "Failed to get batch item pixels: " << e.what() << std::endl;
    }
    return false;
}

// 5. Cleanup
THUNDER_API void thunder_end_run(thunder::Engine* engine) {
    if (!engine) return;
    try {
        engine->endRun();
    } catch (const std::exception& e) {
        std::cerr << "Failed to end run: " << e.what() << std::endl;
    }
}

} // extern "C"
