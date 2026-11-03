//===----------------------------------------------------------------------===//
//                         DuckDB
//
// duckdb/common/reusable_buffer.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/allocator.hpp"
#include "duckdb/common/array_ptr.hpp"

namespace duckdb {

//! Owns reusable storage, without a read position or a logical data length.
class ReusableBuffer {
public:
	//! Returns exactly size writable bytes, reusing allocation capacity when possible.
	//! Previous contents are not guaranteed and previously borrowed ranges must no longer be used.
	unsafe_array_ptr<uint8_t> Allocate(Allocator &allocator, idx_t size) {
		if (size > allocation.GetSize()) {
			auto capacity = NextPowerOfTwo(size);
			// Release the old allocation first to avoid holding both buffers during growth.
			allocation.Reset();
			allocation = allocator.Allocate(capacity);
		}
		return unsafe_array_ptr<uint8_t>(allocation.get(), size);
	}

private:
	AllocatedData allocation;
};

} // namespace duckdb
