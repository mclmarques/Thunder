# Memory managemnt & /IO parameters
**Priority:** Low (Informational)
**Status:** Closed (No immediate action required)

**Summary**
Document OpenCV memory reallocation behavior for `/IO` Image parameters to prevent future debugging confusion.

**Context**
When an `/IO` (input-output) parameter is defined as an Image within the engine, the initial value passed to OpenCV is not a private, isolated copy. Instead, it is a direct view into the shared memory block utilized by the rest of the engine. Under normal circumstances, OpenCV writes new pixel data directly into this existing memory block without issue.

**The Edge Case**
If a specific OpenCV operation determines that the output requires different dimensions (size) than the input image, OpenCV will implicitly allocate a brand-new block of memory rather than mutating the original buffer.

When this occurs, the engine's internal registry remains completely unaware of the newly allocated memory block *unless* the generated integration code explicitly captures and saves the new memory reference back to the registry.

**Current System Status**
This edge case is **currently handled correctly** by the existing code generation logic. The generated code properly catches these swaps and updates the registry.

**Why This Note Exists**
This ticket serves strictly as a historical record. If an issue arises in the future where an `/IO` image operation returns stale, unmodified, or unexpected results—particularly after operations that scale or reshape the matrix—investigators should check if an unhandled OpenCV memory swap has bypassed the registry update step.

**Action Items**

* [x] Document the OpenCV reallocation behavior.
* [x] No code changes required at this time.
* [ ] (Optional) Transition to `vector_Mat` implementation as planned in subsequent sprints.